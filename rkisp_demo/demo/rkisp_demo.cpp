/*
 * rkisp_demo for stream from FEC to MPI
 * AUTHOT : Gray Huang
 * DATA : 2024-10-30
 */

#include <stdio.h>
#include <assert.h>
#include <getopt.h> /* getopt_long() */
#include <fcntl.h> /* low-level i/o */
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <dlfcn.h>
#include <signal.h>
#include <dirent.h>
#include <inttypes.h>
#if ISPDEMO_ENABLE_DRM
#include "drmDsp.h"
#endif
#include "uAPI2/rk_aiq_user_api2_sysctl.h"
#include "uAPI2/rk_aiq_user_api2_debug.h"
#include "sample_image_process.h"
#include "rkisp_demo.h"
#include <termios.h>

#include "uAPI2/rk_aiq_user_api2_ae.h"

#include "ae_algo_demo/third_party_ae_algo.h"
//#include "awb_algo_demo/third_party_awb_algo.h"  //for rk3588
//#include "awb_algo_demo/third_party_awbV32_algo.h" //for rv1106
#include "awb_algo_demo/third_party_awbV39_algo.h" //for rk3576

#include "af_algo_demo/third_party_af_algo.h"
#if USE_NEWSTRUCT
#include "uAPI2/rk_aiq_user_api2_stats.h"
#endif
#if ISPDEMO_ENABLE_RGA && ISPDEMO_ENABLE_DRM
#include "display.h"
#include "rga.h"
#endif

#define CLEAR(x) memset(&(x), 0, sizeof(x))
#define FMT_NUM_PLANES 1

#define BUFFER_COUNT 3

#ifdef ANDROID
#define CAPTURE_RAW_PATH "/data"
#define DEFAULT_CAPTURE_RAW_PATH "/data/capture_image"
#else
#define CAPTURE_RAW_PATH "/tmp"
#define DEFAULT_CAPTURE_RAW_PATH "/tmp/capture_image"
#endif
#define CAPTURE_CNT_FILENAME ".capture_cnt"
#define IQFILE_PATH_MAX_LEN 256
#define LOOP_QUEUE_ONE_RAW_IMAGE
#define DEMO_DISPLAY_TO_HDMI       1
#define DEMO_DISPLAY_TO_DSI        2
#ifdef ISPFEC_API
#include "IspFec/rk_ispfec_api.h"
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <libdrm/drm_mode.h>
#include <drm_fourcc.h>

struct drm_buf {
    int fb_id;
    uint32_t handle;
    uint32_t size;
    uint32_t pitch;
    char *map;
    int dmabuf_fd;
};

static rk_ispfec_ctx_t* g_ispfec_ctx = NULL;
static rk_ispfec_cfg_t g_ispfec_cfg;
struct drm_buf g_drm_buf_pic_out;
struct drm_buf g_drm_buf_xint;
struct drm_buf g_drm_buf_xfra;
struct drm_buf g_drm_buf_yint;
struct drm_buf g_drm_buf_yfra;
#endif

struct buffer {
    void *start;
    size_t length;
    int export_fd;
    int sequence;
};

enum TEST_CTL_TYPE {
    TEST_CTL_TYPE_DEFAULT,
    TEST_CTL_TYPE_REPEAT_INIT_PREPARE_START_STOP_DEINIT,
    TEST_CTL_TYPE_REPEAT_START_STOP,
    TEST_CTL_TYPE_REPEAT_PREPARE_START_STOP,
};

static int silent;
static demo_context_t *g_main_ctx = NULL, *g_second_ctx = NULL;
static bool _if_quit = false;

#ifdef ISPFEC_API
int alloc_drm_buffer(int fd, int width, int height,
                     int bpp, struct drm_buf *buf)
{
    struct drm_mode_create_dumb alloc_arg;
    struct drm_mode_map_dumb mmap_arg;
    struct drm_mode_destroy_dumb destory_arg;
    void *map;
    int ret;

    memset(&alloc_arg, 0, sizeof(alloc_arg));
    alloc_arg.bpp = bpp;
    alloc_arg.width = width;
    alloc_arg.height = height;

    ret = drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &alloc_arg);
    if (ret) {
        printf("failed to create dumb buffer\n");
        return ret;
    }

    memset(&mmap_arg, 0, sizeof(mmap_arg));
    mmap_arg.handle = alloc_arg.handle;
    ret = drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mmap_arg);
    if (ret) {
        printf("failed to create map dumb\n");
        ret = -EINVAL;
        goto destory_dumb;
    }
    map = mmap(0, alloc_arg.size,
               PROT_READ | PROT_WRITE, MAP_SHARED,
               fd, mmap_arg.offset);
    if (map == MAP_FAILED) {
        printf("failed to mmap buffer\n");
        ret = -EINVAL;
        goto destory_dumb;
    }
    ret = drmPrimeHandleToFD(fd, alloc_arg.handle, 0,
                             &buf->dmabuf_fd);
    if (ret) {
        printf("failed to get dmabuf fd\n");
        munmap(map, alloc_arg.size);
        ret = -EINVAL;
        goto destory_dumb;
    }
    buf->size = alloc_arg.size;
    buf->map = (char*)map;

destory_dumb:
    memset(&destory_arg, 0, sizeof(destory_arg));
    destory_arg.handle = alloc_arg.handle;
    drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destory_arg);
    return ret;
}

int free_drm_buffer(int fd, struct drm_buf *buf)
{
    if (buf) {
        close(buf->dmabuf_fd);
        return munmap(buf->map, buf->size);
    }
    return -EINVAL;
}

int init_ispfec_bufs(rk_ispfec_cfg_t* cfg)
{
    int ret = 0;
    int drm_fd = drmOpen("rockchip", NULL);
    if (drm_fd < 0) {
        printf("failed to open rockchip drm\n");
        return -1;
    }

    int mesh_size = rk_ispfec_api_calFecMeshsize(cfg->in_width, cfg->in_height);

    printf("\nmesh_size:%d\n", mesh_size);
    ret = alloc_drm_buffer(drm_fd, mesh_size * 2, 1, 8, &g_drm_buf_xint);
    if (ret)
        goto close_drm_fd;
    printf("xint fd:%d size:%d\n", g_drm_buf_xint.dmabuf_fd, g_drm_buf_xint.size);

    ret = alloc_drm_buffer(drm_fd, mesh_size, 1, 8, &g_drm_buf_xfra);
    if (ret)
        goto free_drm_buf_xint;
    printf("xfra fd:%d size:%d\n", g_drm_buf_xfra.dmabuf_fd, g_drm_buf_xfra.size);

    ret = alloc_drm_buffer(drm_fd, mesh_size * 2, 1, 8, &g_drm_buf_yint);
    if (ret)
        goto free_drm_buf_xfra;
    printf("yint fd:%d size:%d\n", g_drm_buf_yint.dmabuf_fd, g_drm_buf_yint.size);

    ret = alloc_drm_buffer(drm_fd, mesh_size, 1, 8, &g_drm_buf_yfra);
    if (ret)
        goto free_drm_buf_yint;
    printf("yfra fd:%d size:%d\n", g_drm_buf_yfra.dmabuf_fd, g_drm_buf_yfra.size);

    ret = alloc_drm_buffer(drm_fd, cfg->out_width, cfg->out_height * 3 / 2, 8, &g_drm_buf_pic_out);
    if (ret)
        goto free_drm_buf_yfra;
    printf("out pic fd:%d size:%d\n", g_drm_buf_pic_out.dmabuf_fd, g_drm_buf_pic_out.size);

    cfg->mesh_xint.dmaFd = g_drm_buf_xint.dmabuf_fd;
    cfg->mesh_xint.size = g_drm_buf_xint.size;
    cfg->mesh_xint.vir_addr = g_drm_buf_xint.map;

    cfg->mesh_xfra.dmaFd = g_drm_buf_xfra.dmabuf_fd;
    cfg->mesh_xfra.size = g_drm_buf_xfra.size;
    cfg->mesh_xfra.vir_addr = g_drm_buf_xfra.map;

    cfg->mesh_yint.dmaFd = g_drm_buf_yint.dmabuf_fd;
    cfg->mesh_yint.size = g_drm_buf_yint.size;
    cfg->mesh_yint.vir_addr = g_drm_buf_yint.map;

    cfg->mesh_yfra.dmaFd = g_drm_buf_yfra.dmabuf_fd;
    cfg->mesh_yfra.size = g_drm_buf_yfra.size;
    cfg->mesh_yfra.vir_addr = g_drm_buf_yfra.map;

    goto close_drm_fd;

free_drm_buf_pic_out:
    free_drm_buffer(drm_fd, &g_drm_buf_pic_out);
free_drm_buf_yfra:
    free_drm_buffer(drm_fd, &g_drm_buf_yfra);
free_drm_buf_yint:
    free_drm_buffer(drm_fd, &g_drm_buf_yfra);
free_drm_buf_xfra:
    free_drm_buffer(drm_fd, &g_drm_buf_xfra);
free_drm_buf_xint:
    free_drm_buffer(drm_fd, &g_drm_buf_xint);
close_drm_fd:
    close(drm_fd);

    return ret;
}

void deinit_ispfec_bufs()
{
    free_drm_buffer(-1, &g_drm_buf_pic_out);
    free_drm_buffer(-1, &g_drm_buf_yfra);
    free_drm_buffer(-1, &g_drm_buf_yfra);
    free_drm_buffer(-1, &g_drm_buf_xfra);
    free_drm_buffer(-1, &g_drm_buf_xint);
}
#endif

char* get_dev_name(demo_context_t* ctx)
{
    if (ctx->dev_using == 1)
        return ctx->dev_name;
    else if (ctx->dev_using == 2)
        return ctx->dev_name2;
    else if (ctx->dev_using == 3)
        return ctx->dev_name3;
    else if (ctx->dev_using == 4)
        return ctx->dev_name4;
    else if (ctx->dev_using == 5)
        return ctx->dev_name5;
    else {
        ERR("!!!dev_using is not supported!!!");
        return NULL;
    }
}

char* get_sensor_name(demo_context_t* ctx)
{
    return ctx->sns_name;
}

//void test_update_iqfile(const demo_context_t* demo_ctx)
//{
//    char iqfile[IQFILE_PATH_MAX_LEN] = {0};
//
//    printf("\nspecial an new iqfile:\n");
//    strcat(iqfile, demo_ctx->iqpath);
//    strcat(iqfile, "/");
//    if (fgets(iqfile + strlen(iqfile), IQFILE_PATH_MAX_LEN, stdin) != NULL) {
//        char* json = strstr(iqfile, "json");
//
//        if (!json) {
//            printf("[AIQ]input is not an valide json:%s\n", iqfile);
//            return;
//        }
//
//        /* fgets may add '\n' in the end of input, delete it */
//        json += strlen("json");
//        *json = '\0';
//
//        printf("[AIQ] appling new iq file:%s\n", iqfile);
//
//        rk_aiq_uapi2_sysctl_updateIq(demo_ctx->aiq_ctx, iqfile);
//    }
//}

static void errno_exit(demo_context_t *ctx, const char *s)
{
    ERR("%s: %s error %d, %s\n", get_sensor_name(ctx), s, errno, strerror(errno));
    //exit(EXIT_FAILURE);
}

static int xioctl(int fh, int request, void *arg)
{
    int r;
    do {
        r = ioctl(fh, request, arg);
    } while (-1 == r && EINTR == errno);
    return r;
}

static bool get_value_from_file(const char* path, int* value, int* frameId)
{
    const char *delim = " ";
    char buffer[16] = {0};
    int fp;

    fp = open(path, O_RDONLY | O_SYNC);
    if (fp) {
        if (read(fp, buffer, sizeof(buffer)) > 0) {
            char *p = NULL;

            p = strtok(buffer, delim);
            if (p != NULL) {
                *value = atoi(p);
                p = strtok(NULL, delim);
                if (p != NULL)
                    *frameId = atoi(p);
            }
        }
        close(fp);
        return true;
    }

    return false;
}

static int write_yuv_to_file(const void *p,
                             int size, int sequence, demo_context_t *ctx)
{
    char file_name[128] = {0};

    snprintf(file_name, sizeof(file_name),
            "%s/frame%d.yuv",
            ctx->yuv_dir_path,sequence);
    ctx->fp = fopen(file_name, "wb+");
    if (ctx->fp == NULL) {
        ERR("fopen yuv file %s failed!\n", file_name);
        return -1;
    }

    fwrite(p, size, 1, ctx->fp);
    fflush(ctx->fp);

    if (ctx->fp) {
        fclose(ctx->fp);
        ctx->fp = NULL;
    }

    for (int i = 0; i < ctx->capture_yuv_num; i++)
        printf("<");

    printf("\n");
    // printf("write frame%d yuv\n", sequence);

    return 0;
}

static int creat_yuv_dir(const char* path, demo_context_t *ctx)
{
    time_t now;
    struct tm* timenow;

    if (!path)
        return -1;

    time(&now);
    timenow = localtime(&now);
    snprintf(ctx->yuv_dir_path, sizeof(ctx->yuv_dir_path),
             "%s/yuv_%04d-%02d-%02d_%02d-%02d-%02d",
             path,
             timenow->tm_year + 1900,
             timenow->tm_mon + 1,
             timenow->tm_mday,
             timenow->tm_hour,
             timenow->tm_min,
             timenow->tm_sec);

    // printf("mkdir %s for capturing yuv!\n", yuv_dir_path);

    if(mkdir(ctx->yuv_dir_path, 0755) < 0) {
        printf("mkdir %s error!!!\n", ctx->yuv_dir_path);
        return -1;
    }

    ctx->_is_yuv_dir_exist = true;

    return 0;
}

static void process_image(const void *p, int sequence, int size, demo_context_t *ctx)
{
#ifdef CONFIG_MPI
	RK_U32 i, s32Ret;
	
	void * data = RK_MPI_MB_Handle2VirAddr(ctx->venc_ctx.stViFrame.stVFrame.pMbBlk);
	memcpy(data, p, RK_MPI_MB_GetLength(ctx->venc_ctx.stViFrame.stVFrame.pMbBlk));
	RK_MPI_SYS_MmzFlushCache(ctx->venc_ctx.stViFrame.stVFrame.pMbBlk, RK_FALSE);
	//RK_S32 u32DstCount = ((venc_ctx->enMode == TEST_VI_MODE_BIND_VENC_MULTI) ? 2 : 1);
	for (i = 0; i < 2; i++) {
		s32Ret = RK_MPI_VENC_SendFrame(ctx->venc_ctx.stVencCfg[i].s32ChnId, &ctx->venc_ctx.stViFrame, -1);
		if (s32Ret != RK_SUCCESS) {
			RK_LOGE("RK_MPI_VENC_SendFrame chnel:%d err:0x%x!",i, s32Ret);
		}
	}
#endif
    if (ctx->fp && sequence >= ctx->skipCnt && ctx->outputCnt-- > 0) {
        printf(">\n");
        fwrite(p, size, 1, ctx->fp);
        fflush(ctx->fp);
        fsync(fileno(ctx->fp));
    } else if (ctx->fp && sequence >= ctx->skipCnt && ctx->outputCnt-- == 0) {
        fclose(ctx->fp);
        ctx->fp = NULL;
    } else if (ctx->writeFileSync) {
        if (!ctx->is_capture_yuv) {
            char file_name[32] = {0};
            int rawFrameId = 0;

            snprintf(file_name, sizeof(file_name), "%s/%s",
                     CAPTURE_RAW_PATH, CAPTURE_CNT_FILENAME);
            get_value_from_file(file_name, &ctx->capture_yuv_num, &rawFrameId);

            /*
             * printf("%s: rawFrameId: %d, sequence: %d\n", __FUNCTION__,
             *        rawFrameId, sequence);
             */

            sequence += 1;
            if (ctx->capture_yuv_num > 0 && \
                    ((sequence >= rawFrameId && rawFrameId > 0) || sequence < 2))
                ctx->is_capture_yuv = true;
        }

        if (ctx->is_capture_yuv) {
            if (!ctx->_is_yuv_dir_exist) {
                creat_yuv_dir(DEFAULT_CAPTURE_RAW_PATH, ctx);
            }

            if (ctx->_is_yuv_dir_exist) {
                write_yuv_to_file(p, size, sequence, ctx);
                rk_aiq_uapi2_debug_captureRawNotify(ctx->aiq_ctx);
            }

            if (ctx->capture_yuv_num-- == 0) {
                ctx->is_capture_yuv = false;
                ctx->_is_yuv_dir_exist = false;
            }
        }
    }
}

static int read_frame(demo_context_t *ctx)
{
    struct v4l2_buffer buf;
    int i, bytesused;
    int buf_fd = -1;
    void* buf_addr = NULL;

    while (ctx->use_poll) {
        fd_set fds;
        struct timeval tv = { ctx->use_poll ? 2 : 0, 0 };
        int r = 0;

        FD_ZERO(&fds);
        FD_SET(ctx->fd, &fds);

        r = select(ctx->fd + 1, &fds, NULL, NULL, &tv);

        if (r == -1) {
            if (EINTR == errno)
                continue;
            ERR("select error: %s\n", strerror(errno));
            exit(EXIT_FAILURE);
        }

        if (r == 0) {
            ERR("select timeout\n");
            exit(EXIT_FAILURE);
        }

        if (FD_ISSET(ctx->fd, &fds))
            break;
    }

    CLEAR(buf);

    buf.type = ctx->buf_type;
    buf.memory = V4L2_MEMORY_MMAP;

    struct v4l2_plane planes[FMT_NUM_PLANES];
    memset(planes, 0, sizeof(struct v4l2_plane)*FMT_NUM_PLANES);
    if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == ctx->buf_type) {
        buf.m.planes = planes;
        buf.length = FMT_NUM_PLANES;
    }

    if (-1 == xioctl(ctx->fd, VIDIOC_DQBUF, &buf))
        errno_exit(ctx, "VIDIOC_DQBUF");

    i = buf.index;

    if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == ctx->buf_type)
        bytesused = buf.m.planes[0].bytesused;
    else
        bytesused = buf.bytesused;

    buf_fd = ctx->buffers[i].export_fd;
    buf_addr = ctx->buffers[i].start;

#if ISPDEMO_ENABLE_DRM
#ifdef ISPFEC_API

    int dstFd = g_drm_buf_pic_out.dmabuf_fd;
    buf_fd = dstFd;
    buf_addr = g_drm_buf_pic_out.map;
    rk_ispfec_api_process(g_ispfec_ctx, ctx->buffers[i].export_fd, dstFd);
#endif

    if (ctx->vop) {
        int dispWidth, dispHeight;

        if (ctx->width > 1920)
            dispWidth = 1920;
        else
            dispWidth = ctx->width;

        if (ctx->height > 1080)
            dispHeight = 1080;
        else
            dispHeight = ctx->height;

#ifndef Android
#ifndef NO_RGA_DISPLAY
        if (strlen(ctx->dev_name) && strlen(ctx->dev_name2)) {
            if (ctx->dev_using == 1)
                display_win1(buf_addr, buf_fd,  RK_FORMAT_YCbCr_420_SP, dispWidth, dispHeight, 0);
            else
                display_win2(buf_addr, buf_fd,  RK_FORMAT_YCbCr_420_SP, dispWidth, dispHeight, 0);
        } else {
            drmDspFrame(ctx->width, ctx->height, dispWidth, dispHeight, buf_fd, buf_addr, DRM_FORMAT_NV12);
        }
#else
        {
            drmDspFrame(ctx->width, ctx->height, dispWidth, dispHeight, buf_fd, buf_addr, DRM_FORMAT_NV12);
        }
#endif
#else
        drmDspFrame(ctx->width, ctx->height, dispWidth, dispHeight, buf_fd, buf_addr, DRM_FORMAT_NV12);
#endif
    }

    process_image(buf_addr,  buf.sequence, bytesused, ctx);

#endif
    if (-1 == xioctl(ctx->fd, VIDIOC_QBUF, &buf))
        errno_exit(ctx, "VIDIOC_QBUF");

    return 1;
}

static int read_frame_pp_oneframe(demo_context_t *ctx)
{
    struct v4l2_buffer buf;
    struct v4l2_buffer buf_pp;
    int i, ii = 0, bytesused;
    static int first_time = 1;

    CLEAR(buf);
    // dq one buf from isp mp
    DBG("------ dq 1 from isp mp --------------\n");
    buf.type = ctx->buf_type;
    buf.memory = V4L2_MEMORY_MMAP;

    struct v4l2_plane planes[FMT_NUM_PLANES];
    if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == ctx->buf_type) {
        buf.m.planes = planes;
        buf.length = FMT_NUM_PLANES;
    }

    if (-1 == xioctl(ctx->fd_isp_mp, VIDIOC_DQBUF, &buf))
        errno_exit(ctx, "VIDIOC_DQBUF");

    i = buf.index;

    if (first_time ) {
        DBG("------ dq 2 from isp mp --------------\n");
        if (-1 == xioctl(ctx->fd_isp_mp, VIDIOC_DQBUF, &buf))
            errno_exit(ctx, "VIDIOC_DQBUF");

        ii = buf.index;
    }

    if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == ctx->buf_type)
        bytesused = buf.m.planes[0].bytesused;
    else
        bytesused = buf.bytesused;

    // queue to ispp input
    DBG("------ queue 1 index %d to ispp input --------------\n", i);
    CLEAR(buf_pp);
    buf_pp.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    buf_pp.memory = V4L2_MEMORY_DMABUF;
    buf_pp.index = i;

    struct v4l2_plane planes_pp[FMT_NUM_PLANES];
    memset(planes_pp, 0, sizeof(planes_pp));
    buf_pp.m.planes = planes_pp;
    buf_pp.length = FMT_NUM_PLANES;
    buf_pp.m.planes[0].m.fd = ctx->buffers_mp[i].export_fd;

    if (-1 == xioctl(ctx->fd_pp_input, VIDIOC_QBUF, &buf_pp))
        errno_exit(ctx, "VIDIOC_QBUF");

    if (first_time ) {
        DBG("------ queue 2 index %d to ispp input --------------\n", ii);
        buf_pp.index = ii;
        buf_pp.m.planes[0].m.fd = ctx->buffers_mp[ii].export_fd;
        if (-1 == xioctl(ctx->fd_pp_input, VIDIOC_QBUF, &buf_pp))
            errno_exit(ctx, "VIDIOC_QBUF");
    }
    // read frame from ispp sharp/scale
    DBG("------ readframe from output --------------\n");
    read_frame(ctx);
    // dq from pp input
    DBG("------ dq 1 from ispp input--------------\n");
    if (-1 == xioctl(ctx->fd_pp_input, VIDIOC_DQBUF, &buf_pp))
        errno_exit(ctx, "VIDIOC_DQBUF");
    // queue back to mp
    DBG("------ queue 1 index %d back to isp mp--------------\n", buf_pp.index);
    buf.index = buf_pp.index;
    if (-1 == xioctl(ctx->fd_isp_mp, VIDIOC_QBUF, &buf))
        errno_exit(ctx, "VIDIOC_QBUF");

    first_time = 0;
    return 1;
}

static void mainloop(demo_context_t *ctx)
{
    while ((ctx->frame_count == -1) || (ctx->frame_count-- > 0)) {
        if (ctx->pponeframe) {
            read_frame_pp_oneframe(ctx);
        } else {
            read_frame(ctx);
            XCAM_STATIC_FPS_CALCULATION(rkisp_demo, 30);
        }
    }
}

static void stop_capturing(demo_context_t *ctx)
{
    enum v4l2_buf_type type;

    type = ctx->buf_type;
    if (-1 == xioctl(ctx->fd, VIDIOC_STREAMOFF, &type))
        errno_exit(ctx, "VIDIOC_STREAMOFF");
}

static void stop_capturing_pp_oneframe(demo_context_t *ctx)
{
    enum v4l2_buf_type type;

    type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (-1 == xioctl(ctx->fd_pp_input, VIDIOC_STREAMOFF, &type))
        errno_exit(ctx, "VIDIOC_STREAMOFF ppinput");
    type = ctx->buf_type;
    if (-1 == xioctl(ctx->fd_isp_mp, VIDIOC_STREAMOFF, &type))
        errno_exit(ctx, "VIDIOC_STREAMOFF ispmp");
}

static void start_capturing(demo_context_t *ctx)
{
    unsigned int i;
    enum v4l2_buf_type type;

    for (i = 0; i < ctx->n_buffers; ++i) {
        struct v4l2_buffer buf;

        CLEAR(buf);
        buf.type = ctx->buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == ctx->buf_type) {
            struct v4l2_plane planes[FMT_NUM_PLANES];

            buf.m.planes = planes;
            buf.length = FMT_NUM_PLANES;
        }
        if (-1 == xioctl(ctx->fd, VIDIOC_QBUF, &buf))
            errno_exit(ctx, "VIDIOC_QBUF");
    }
    type = ctx->buf_type;
    DBG("%s:-------- stream on output -------------\n", get_sensor_name(ctx));

    if (-1 == xioctl(ctx->fd, VIDIOC_STREAMON, &type))
        errno_exit(ctx, "VIDIOC_STREAMON");
}

static void start_capturing_pp_oneframe(demo_context_t *ctx)
{
    unsigned int i;
    enum v4l2_buf_type type;

    type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    DBG("%s:-------- stream on pp input -------------\n", get_sensor_name(ctx));
    if (-1 == xioctl(ctx->fd_pp_input, VIDIOC_STREAMON, &type))
        errno_exit(ctx, "VIDIOC_STREAMON pp input");

    type = ctx->buf_type;
    for (i = 0; i < ctx->n_buffers; ++i) {
        struct v4l2_buffer buf;

        CLEAR(buf);
        buf.type = ctx->buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == ctx->buf_type) {
            struct v4l2_plane planes[FMT_NUM_PLANES];

            buf.m.planes = planes;
            buf.length = FMT_NUM_PLANES;
        }
        if (-1 == xioctl(ctx->fd_isp_mp, VIDIOC_QBUF, &buf))
            errno_exit(ctx, "VIDIOC_QBUF");
    }
    DBG("%s:-------- stream on isp mp -------------\n", get_sensor_name(ctx));
    if (-1 == xioctl(ctx->fd_isp_mp, VIDIOC_STREAMON, &type))
        errno_exit(ctx, "VIDIOC_STREAMON ispmp");
}


static void uninit_device(demo_context_t *ctx)
{
    unsigned int i;
    if (ctx->n_buffers == 0)
        return;

    for (i = 0; i < ctx->n_buffers; ++i) {
        if (-1 == munmap(ctx->buffers[i].start, ctx->buffers[i].length))
            errno_exit(ctx, "munmap");

        close(ctx->buffers[i].export_fd);
    }

    free(ctx->buffers);
    ctx->n_buffers = 0;
}

static void uninit_device_pp_oneframe(demo_context_t *ctx)
{
    unsigned int i;

    for (i = 0; i < ctx->n_buffers; ++i) {
        if (-1 == munmap(ctx->buffers_mp[i].start, ctx->buffers_mp[i].length))
            errno_exit(ctx, "munmap");

        close(ctx->buffers_mp[i].export_fd);
    }

    free(ctx->buffers_mp);
}

static void init_mmap(int pp_onframe, demo_context_t *ctx)
{
    struct v4l2_requestbuffers req;
    int fd_tmp = -1;

    CLEAR(req);

    if (pp_onframe)
        fd_tmp = ctx->fd_isp_mp ;
    else
        fd_tmp = ctx->fd;

    req.count = BUFFER_COUNT;
    req.type = ctx->buf_type;
    req.memory = V4L2_MEMORY_MMAP;

    struct buffer *tmp_buffers = NULL;

    if (-1 == xioctl(fd_tmp, VIDIOC_REQBUFS, &req)) {
        if (EINVAL == errno) {
            ERR("%s: %s does not support "
                "memory mapping\n", get_sensor_name(ctx), get_dev_name(ctx));
            //exit(EXIT_FAILURE);
        } else {
            errno_exit(ctx, "VIDIOC_REQBUFS");
        }
    }

    if (req.count < 2) {
        ERR("%s: Insufficient buffer memory on %s\n", get_sensor_name(ctx),
            get_dev_name(ctx));
        //exit(EXIT_FAILURE);
    }

    tmp_buffers = (struct buffer*)calloc(req.count, sizeof(struct buffer));

    if (!tmp_buffers) {
        ERR("%s: Out of memory\n", get_sensor_name(ctx));
        //exit(EXIT_FAILURE);
    }

    if (pp_onframe)
        ctx->buffers_mp = tmp_buffers;
    else
        ctx->buffers = tmp_buffers;

    for (ctx->n_buffers = 0; ctx->n_buffers < req.count; ++ctx->n_buffers) {
        struct v4l2_buffer buf;
        struct v4l2_plane planes[FMT_NUM_PLANES];
        CLEAR(buf);
        CLEAR(planes);

        buf.type = ctx->buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = ctx->n_buffers;

        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == ctx->buf_type) {
            buf.m.planes = planes;
            buf.length = FMT_NUM_PLANES;
        }

        if (-1 == xioctl(fd_tmp, VIDIOC_QUERYBUF, &buf))
            errno_exit(ctx, "VIDIOC_QUERYBUF");

        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == ctx->buf_type) {
            tmp_buffers[ctx->n_buffers].length = buf.m.planes[0].length;
            tmp_buffers[ctx->n_buffers].start =
                mmap(NULL /* start anywhere */,
                     buf.m.planes[0].length,
                     PROT_READ | PROT_WRITE /* required */,
                     MAP_SHARED /* recommended */,
                     fd_tmp, buf.m.planes[0].m.mem_offset);
        } else {
            tmp_buffers[ctx->n_buffers].length = buf.length;
            tmp_buffers[ctx->n_buffers].start =
                mmap(NULL /* start anywhere */,
                     buf.length,
                     PROT_READ | PROT_WRITE /* required */,
                     MAP_SHARED /* recommended */,
                     fd_tmp, buf.m.offset);
        }

        if (MAP_FAILED == tmp_buffers[ctx->n_buffers].start)
            errno_exit(ctx, "mmap");

        // export buf dma fd
        struct v4l2_exportbuffer expbuf;
        xcam_mem_clear (expbuf);
        expbuf.type = ctx->buf_type;
        expbuf.index = ctx->n_buffers;
        expbuf.flags = O_CLOEXEC;
        if (xioctl(fd_tmp, VIDIOC_EXPBUF, &expbuf) < 0) {
            errno_exit(ctx, "get dma buf failed\n");
        } else {
            DBG("%s: get dma buf(%u)-fd: %d\n", get_sensor_name(ctx), ctx->n_buffers, expbuf.fd);
        }
        tmp_buffers[ctx->n_buffers].export_fd = expbuf.fd;
    }
}

static void init_input_dmabuf_oneframe(demo_context_t *ctx) {
    struct v4l2_requestbuffers req;

    CLEAR(req);

    printf("%s:-------- request pp input buffer -------------\n", get_sensor_name(ctx));
    req.count = BUFFER_COUNT;
    req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    req.memory = V4L2_MEMORY_DMABUF;

    if (-1 == xioctl(ctx->fd_pp_input, VIDIOC_REQBUFS, &req)) {
        if (EINVAL == errno) {
            ERR("does not support "
                "DMABUF\n");
            exit(EXIT_FAILURE);
        } else {
            errno_exit(ctx, "VIDIOC_REQBUFS");
        }
    }

    if (req.count < 2) {
        ERR("Insufficient buffer memory on %s\n",
            get_dev_name(ctx));
        exit(EXIT_FAILURE);
    }
    printf("%s:-------- request isp mp buffer -------------\n", get_sensor_name(ctx));
    init_mmap(true, ctx);
}

static void init_device(demo_context_t *ctx)
{
    struct v4l2_capability cap;
    struct v4l2_format fmt;

    if (-1 == xioctl(ctx->fd, VIDIOC_QUERYCAP, &cap)) {
        if (EINVAL == errno) {
            ERR("%s: %s is no V4L2 device\n", get_sensor_name(ctx),
                get_dev_name(ctx));
            //exit(EXIT_FAILURE);
        } else {
            errno_exit(ctx, "VIDIOC_QUERYCAP");
        }
    }

    if (!(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) &&
            !(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE_MPLANE)) {
        ERR("%s: %s is not a video capture device, capabilities: %x\n",
            get_sensor_name(ctx), get_dev_name(ctx), cap.capabilities);
        //exit(EXIT_FAILURE);
    }

    if (!(cap.capabilities & V4L2_CAP_STREAMING)) {
        ERR("%s: %s does not support streaming i/o\n", get_sensor_name(ctx),
            get_dev_name(ctx));
        //exit(EXIT_FAILURE);
    }

    if (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) {
        ctx->buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        CLEAR(fmt);
        fmt.type = ctx->buf_type;
        fmt.fmt.pix.width = ctx->width;
        fmt.fmt.pix.height = ctx->height;
        fmt.fmt.pix.pixelformat = ctx->format;
        fmt.fmt.pix.field = V4L2_FIELD_INTERLACED;
        if (ctx->limit_range)
            fmt.fmt.pix.quantization = V4L2_QUANTIZATION_LIM_RANGE;
        else
            fmt.fmt.pix.quantization = V4L2_QUANTIZATION_FULL_RANGE;
    } else if (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE_MPLANE) {
        ctx->buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        CLEAR(fmt);
        fmt.type = ctx->buf_type;
        fmt.fmt.pix_mp.width = ctx->width;
        fmt.fmt.pix_mp.height = ctx->height;
        fmt.fmt.pix_mp.pixelformat = ctx->format;
        fmt.fmt.pix_mp.field = V4L2_FIELD_INTERLACED;
        if (ctx->limit_range)
            fmt.fmt.pix_mp.quantization = V4L2_QUANTIZATION_LIM_RANGE;
        else
            fmt.fmt.pix_mp.quantization = V4L2_QUANTIZATION_FULL_RANGE;
    }

    if (-1 == xioctl(ctx->fd, VIDIOC_S_FMT, &fmt))
        errno_exit(ctx, "VIDIOC_S_FMT");

    init_mmap(false, ctx);
}

static void init_device_pp_oneframe(demo_context_t *ctx)
{
    // TODO, set format and link, now do with setup_link.sh
    init_input_dmabuf_oneframe(ctx);
}

static void close_device(demo_context_t *ctx)
{
    if (-1 == close(ctx->fd))
        errno_exit(ctx, "close");

    ctx->fd = -1;
}

static void open_device(demo_context_t *ctx)
{
    printf("-------- open output dev_name:%s -------------\n", get_dev_name(ctx));

    if (!ctx->use_poll)
        ctx->fd = open(get_dev_name(ctx), O_RDWR /* required */ /*| O_NONBLOCK*/, 0);
    else
        ctx->fd = open(get_dev_name(ctx), O_RDWR | O_CLOEXEC | O_NONBLOCK, 0);

    if (-1 == ctx->fd) {
        ERR("Cannot open '%s': %d, %s\n",
            get_dev_name(ctx), errno, strerror(errno));
        exit(EXIT_FAILURE);
    }
}

static void close_device_pp_oneframe(demo_context_t *ctx)
{
    if (-1 == close(ctx->fd_pp_input))
        errno_exit(ctx, "close");

    ctx->fd_pp_input = -1;

    if (-1 == close(ctx->fd_isp_mp))
        errno_exit(ctx, "close");

    ctx->fd_isp_mp = -1;
}

static void open_device_pp_oneframe(demo_context_t *ctx)
{
    printf("-------- open pp input(video13) -------------\n");
    ctx->fd_pp_input = open("/dev/video13", O_RDWR /* required */ /*| O_NONBLOCK*/, 0);

    if (-1 == ctx->fd_pp_input) {
        ERR("Cannot open '%s': %d, %s\n",
            get_dev_name(ctx), errno, strerror(errno));
        exit(EXIT_FAILURE);
    }

    printf("-------- open isp mp(video0) -------------\n");
    ctx->fd_isp_mp = open("/dev/video0", O_RDWR /* required */ /*| O_NONBLOCK*/, 0);

    if (-1 == ctx->fd_isp_mp ) {
        ERR("Cannot open '%s': %d, %s\n",
            get_dev_name(ctx), errno, strerror(errno));
        exit(EXIT_FAILURE);
    }
}

static void uninit_device_pp_onframe(demo_context_t *ctx)
{
    unsigned int i;

    for (i = 0; i < ctx->n_buffers; ++i) {
        if (-1 == munmap(ctx->buffers_mp[i].start, ctx->buffers_mp[i].length))
            errno_exit(ctx, "munmap");
        close(ctx->buffers_mp[i].export_fd);
    }

    free(ctx->buffers_mp);
}

static void parse_args(int argc, char **argv, demo_context_t *ctx)
{
    int c;
    int digit_optind = 0;
    optind = 0;
    while (1) {
        int this_option_optind = optind ? optind : 1;
        int option_index = 0;
        static struct option long_options[] = {
            {"width",    required_argument, 0, 'w' },
            {"height",   required_argument, 0, 'h' },
            {"format",   required_argument, 0, 'f' },
            {"device",   required_argument, 0, 'd' },
            {"stream-to",   required_argument, 0, 'o' },
            {"stream-count",   required_argument, 0, 'n' },
            {"stream-skip",   required_argument, 0, 'k' },
            {"count",    required_argument, 0, 'c' },
            {"help",     no_argument,       0, 'p' },
            {"silent",   no_argument,       0, 's' },
            {"vop",     optional_argument, 0, 'v' },
            {"rkaiq",   no_argument,       0, 'r' },
            {"pponeframe",   no_argument,       0, 'm' },
            {"hdr",   required_argument,       0, 'a' },
            {"sync-to-raw", no_argument, 0, 'e' },
            {"limit", no_argument, 0, 'l' },
            {"ctl", required_argument, 0, 't' },
            {"iqpath", required_argument, 0, '1' },
            {"orp", required_argument, 0, '2' },
            //{"sensor",   required_argument,       0, 'b' },
            {"camgroup",   no_argument,       0, '3' },
            {"stream-poll",   no_argument,       0, '4' },
            {0,          0,                 0,  0  }
        };

        //c = getopt_long(argc, argv, "w:h:f:i:d:o:c:ps",
        //c = getopt_long(argc, argv, "w:h:f:i:g:j:y:d:o:c:n:k:a:t:1:2:v::34mpserl",
        c = getopt_long(argc, argv, "w:h:f:d:o:c:n:k:a:t:1:2:v::34mpserl",
                        long_options, &option_index);
        if (c == -1)
            break;

        switch (c) {
        case 'c':
            ctx->frame_count = atoi(optarg);
            break;
        case 'w':
            ctx->width = atoi(optarg);
            break;
        case 'h':
            ctx->height = atoi(optarg);
            break;
        case 'f':
            ctx->format = v4l2_fourcc(optarg[0], optarg[1], optarg[2], optarg[3]);
            break;
        case 'd':
            strcpy(ctx->dev_name, optarg);
            break;
        case 'o':
            strcpy(ctx->out_file, optarg);
            ctx->writeFile = 1;
            break;
        case 'n':
            ctx->outputCnt = atoi(optarg);
            break;
        case 'k':
            ctx->skipCnt = atoi(optarg);
            break;
        case 's':
            silent = 1;
            break;
        case 'v':
            if (optarg != NULL) {
                if (atoi(optarg) == DEMO_DISPLAY_TO_DSI) {
                    ctx->vop = DEMO_DISPLAY_TO_DSI;
                    DBG("Display to DSI\n");
                } else {
                    ctx->vop = DEMO_DISPLAY_TO_HDMI;
                    DBG("Display to HDMI\n");
                }
            } else {
                ctx->vop = DEMO_DISPLAY_TO_HDMI;
                DBG("Display to HDMI\n");
            }
            break;
        case 'r':
            ctx->rkaiq = 1;
            break;
        case 'm':
            ctx->pponeframe = 1;
            break;
        case 'a':
            ctx->hdrmode = atoi(optarg);
            break;
        case 'e':
            ctx->writeFileSync = 1;
            break;
        case 'l':
            ctx->limit_range = 1;
            break;
        case '1':
            strcpy(ctx->iqpath, optarg);
            break;
        case '2':
        {
            // parse raw fmt
            char* raw_dir = strstr(optarg, ",");
            if (!raw_dir) {
                printf("orp dir error ! \n");
                exit(-1);
            }
            size_t raw_dir_str_len = raw_dir - optarg;
            strncpy(ctx->orppath, optarg, raw_dir_str_len);

            char* raw_fmt_w_start = raw_dir + 1;
            int raw_width = atoi(raw_fmt_w_start);
            if (raw_width == 0) {
                printf("orp raw_width error ! \n");
                exit(-1);
            }
            ctx->orpRawW = raw_width;
            char* raw_fmt_h_start = strstr(raw_fmt_w_start, ":") + 1;
            if (!raw_fmt_h_start) {
                printf("orp raw_h error ! \n");
                exit(-1);
            }
            int raw_height = atoi(raw_fmt_h_start);
            ctx->orpRawH = raw_height;

            char* raw_fmt_pix_start = strstr(raw_fmt_h_start, ":") + 1;
            strcpy(ctx->orpRawFmt, raw_fmt_pix_start);

            char* rawbuf_type = strstr(raw_fmt_pix_start, ",");
            if (rawbuf_type) {
                rawbuf_type += 1;
                if (!strcmp(rawbuf_type, "RAW_ADDR"))
                    ctx->orpRawBufType = RK_AIQ_RAW_ADDR;
                else if (!strcmp(rawbuf_type, "RAW_FD"))
                    ctx->orpRawBufType = RK_AIQ_RAW_FD;
                else if (!strcmp(rawbuf_type, "RAW_DATA"))
                    ctx->orpRawBufType = RK_AIQ_RAW_DATA;
                else
                    ctx->orpRawBufType = RK_AIQ_RAW_FILE;
            }

            printf("orp_path:%s, w:%d,h:%d, pix:%s, rawbuf_type:%s\n",
                   ctx->orppath, raw_width, raw_height, ctx->orpRawFmt, rawbuf_type);
            ctx->isOrp = true;
        }
        break;
        case 't':
            ctx->ctl_type = atoi(optarg);
            break;
        case '3':
            ctx->camGroup = true;
            break;
        case '4':
            ctx->use_poll = true;
            break;
        case '?':
        case 'p':
            ERR("Usage: %s to capture rkisp1 frames\n"
                "         --width,  default 3840,            optional, width of image\n"
                "         --height, default 2160,            optional, height of image\n"
                "         --format, default NV12,            optional, fourcc of format\n"
                "         --count,  default 500,             optional, how many frames to capture\n"
                "         --device,                          required, path of video device1\n"
                "         --vop,                             optional, drm display\n"
                "                                            vop=2 -> display to DSI, others -> display to HDMI\n"
                "         --rkaiq,                           optional, auto image quality\n"
                "         --silent,                          optional, subpress debug log\n"
                "         --pponeframe,                      optional, pp oneframe readback mode\n"
                "         --hdr <val>,                       optional, hdr mode, val 2 means hdrx2, 3 means hdrx3 \n"
                "         --sync-to-raw,                     optional, write yuv files in sync with raw\n"
                "         --limit,                           optional, yuv limit range\n"
                "         --ctl <val>,                       optional, sysctl procedure test \n"
                "         --iqpath <val>,                    optional, absolute path of iq file dir \n"
                "         --orp <raw_dir,w:h:raw_fmt>,       optional, absolute path of raw files dir \n"
                "                                            raw_fmt: BG10 -> SBGGR10, GB10 -> SGBRG10 \n"
                "                                                     BA10 -> SGRBG10, RG10 -> SRGGB10 \n"
                "                                            rawbuf_type: RAW_ADDR, RAW_FD, RAW_DATA, RAW_FILE \n"
                "         --stream-poll                      use non-blocking mode and select() to stream.\n",
                argv[0]);
            exit(-1);

        default:
            ERR("?? getopt returned character code 0%o ??\n", c);
        }
    }

    if (strlen(ctx->dev_name) == 0) {
        ERR("%s: arguments --output and --device are required\n", get_sensor_name(ctx));
        //exit(-1);
    }

}

static void deinit(demo_context_t *ctx)
{
    _if_quit = true;
    stop_capturing(ctx);

#ifdef CONFIG_MPI
    RK_MPI_SYS_Exit();
	if (ctx->venc_ctx.stPool)
		RK_MPI_MB_DestroyPool(ctx->venc_ctx.stPool);
#endif

    if (ctx->pponeframe)
        stop_capturing_pp_oneframe(ctx);
    if (ctx->aiq_ctx) {
        printf("%s:-------- stop aiq -------------\n", get_sensor_name(ctx));
        rk_aiq_uapi2_sysctl_stop(ctx->aiq_ctx, false);
    } else if (ctx->camgroup_ctx) {
        if (ctx->dev_using == 1) {
            printf("%s:-------- stop aiq camgroup -------------\n", get_sensor_name(ctx));
            rk_aiq_uapi2_camgroup_stop(ctx->camgroup_ctx);

        }
    }

    if (ctx->aiq_ctx) {
        printf("%s:-------- deinit aiq -------------\n", get_sensor_name(ctx));
        rk_aiq_uapi2_sysctl_deinit(ctx->aiq_ctx);
        printf("%s:-------- deinit aiq end -------------\n", get_sensor_name(ctx));
    } else if (ctx->camgroup_ctx) {
        if (ctx->dev_using == 1) {
            printf("%s:-------- deinit aiq camgroup -------------\n", get_sensor_name(ctx));
            rk_aiq_uapi2_camgroup_destroy(ctx->camgroup_ctx);
            ctx->camgroup_ctx = NULL;
            printf("%s:-------- deinit aiq camgroup end -------------\n", get_sensor_name(ctx));
        }
    }

#ifdef ISPFEC_API
    rk_ispfec_api_deinit(g_ispfec_ctx);
    g_ispfec_ctx = NULL;
#endif

    uninit_device(ctx);
    if (ctx->pponeframe)
        uninit_device_pp_oneframe(ctx);
    close_device(ctx);
    if (ctx->pponeframe)
        close_device_pp_oneframe(ctx);

    while (!list_empty(&ctx->queue)) {
        fakecam_rawbuffer* buf = list_first_entry(&ctx->queue, fakecam_rawbuffer, list);
        list_del(&buf->list);
    }

    if (ctx->fp)
        fclose(ctx->fp);
}
static void signal_handle(int signo)
{
    printf("force exit signo %d !!!\n", signo);

    if (g_main_ctx) {
        g_main_ctx->frame_count = 0;
        stop_capturing(g_main_ctx);
        if (g_main_ctx->camGroup && g_second_ctx)
            stop_capturing(g_second_ctx);
        deinit(g_main_ctx);
        g_main_ctx = NULL;
    }
    if (g_second_ctx) {
        g_second_ctx->frame_count = 0;
        deinit(g_second_ctx);
        g_second_ctx = NULL;
    }
    exit(0);
}


int compare_versions(const void *a, const void *b) {
    const char *version1 = *(const char **)a;
    const char *version2 = *(const char **)b;
    int result = strverscmp(version1, version2);
    return result;
}

// functions versionsort
static void getVersionFiles(char* dir, char** raw_files, int *filenum) {
    FILE *fp;
    char path[1024];
    int raw_flies_num = 0;

    char cmd[512] = { "ls "};
    strcat(cmd, dir);
    fp = popen(cmd, "r");
    if (fp == NULL) {
        printf("Failed to run command\n" );
                exit(1);
    }

    while (fgets(path, sizeof(path)-1, fp) != NULL) {
        if (strstr(path, ".raw") || strstr(path, ".rkraw"))
            raw_files[raw_flies_num++] = strdup(path);
    }

    qsort(raw_files, raw_flies_num, sizeof(char*), compare_versions);

    pclose(fp);
    *filenum =  raw_flies_num;
}

static int enqueueRkRawBuf(demo_context_t* demo_ctx, const char* full_name) {
    FILE* ofp = fopen(full_name, "rb");
    if (!ofp) {
        ERR("Failed to open file %s\n", full_name);
        return -1;
    }

    struct stat file_stat;
    if (fstat(fileno(ofp), &file_stat) == -1) {
        ERR("Failed to get file size\n");
		if (ofp)
			fclose(ofp);
		return -1;
    }

    if (!demo_ctx->rawBufs[0].vaddr) {
        for (int i = 0; i < RAWBUF_MAX_FRAME; i++) {
            void* buf = malloc(file_stat.st_size);
            if (!buf) {
                ERR("Failed to malloc size %" PRId64 "\n", file_stat.st_size);
				if (ofp)
					fclose(ofp);
				return -1;
            }

            demo_ctx->rawBufs[i].index = i;
            demo_ctx->rawBufs[i].vaddr = buf;

            list_add_tail(&demo_ctx->rawBufs[i].list, &demo_ctx->queue);
        }
    }

#ifdef LOOP_QUEUE_ONE_RAW_IMAGE
    size_t bytesRead = fread(demo_ctx->rawBufs[0].vaddr, 1, file_stat.st_size, ofp);
    if (bytesRead <= 0) {
        ERR("Failed to read file %s\n", full_name);
		if (ofp)
			fclose(ofp);
		return -1;
    }

    for (int i = 1; i < RAWBUF_MAX_FRAME; i++)
        memcpy(demo_ctx->rawBufs[i].vaddr, demo_ctx->rawBufs[0].vaddr, bytesRead);

    while (!demo_ctx->orpStop) {
        pthread_mutex_lock(&demo_ctx->mutex);
        if (!list_empty(&demo_ctx->queue)) {
            fakecam_rawbuffer* buf =
                list_first_entry(&demo_ctx->queue,
                        fakecam_rawbuffer,
                        list);
            list_del(&buf->list);

            pthread_mutex_unlock(&demo_ctx->mutex);

            if (rk_aiq_uapi2_sysctl_enqueueRkRawBuf(demo_ctx->aiq_ctx, buf->vaddr, false) < 0) {
                ERR("Failed to get enqueueRkRawBuf\n");
				if (ofp)
					fclose(ofp);
				return -1;
            }
        } else {
            pthread_mutex_unlock(&demo_ctx->mutex);
            usleep(5 * 1000);
        }
    }
#else
    pthread_mutex_lock(&demo_ctx->mutex);
    if (!list_empty(&demo_ctx->queue)) {
        fakecam_rawbuffer* buf =
            list_first_entry(&demo_ctx->queue,
                    fakecam_rawbuffer,
                    list);
        list_del(&buf->list);
        pthread_mutex_unlock(&demo_ctx->mutex);

        size_t bytesRead = fread(buf->vaddr, 1, file_stat.st_size, ofp);
        if (bytesRead <= 0) {
            ERR("Failed to read file %s\n", full_name);
			if (ofp)
				fclose(ofp);
			return -1;
        }

        if (rk_aiq_uapi2_sysctl_enqueueRkRawBuf(demo_ctx->aiq_ctx, buf->vaddr, false) < 0) {
            ERR("Failed to get enqueueRkRawBuf\n");
        }
    } else {
        pthread_mutex_unlock(&demo_ctx->mutex);
        usleep(5 * 1000);
    }
#endif

    if (ofp)
        fclose(ofp);

    return 0;
}

static void* test_offline_thread(void* args) {
    pthread_detach (pthread_self());
    demo_context_t* demo_ctx = (demo_context_t*) args;
    char* raw_files[512];
    int raw_flies_num = 0;
    if (strlen(demo_ctx->orppath)) {
        getVersionFiles(demo_ctx->orppath, raw_files, &raw_flies_num);
    }

    while (!demo_ctx->orpStop) {
        for (int i = 0; i < raw_flies_num && !demo_ctx->orpStop; i++) {
            char full_name[512];
            strcpy(full_name, demo_ctx->orppath);
            strcat(full_name, raw_files[i]);
            int length = strlen(full_name);
            if (length > 0 && full_name[length - 1] == '\n') {
                full_name[length - 1] = '\0';
            }
            DBG("process raw : %s \n", full_name);

            if (demo_ctx->orpRawBufType == RK_AIQ_RAW_FILE) {
                if (!demo_ctx->camGroup)
                    rk_aiq_uapi2_sysctl_enqueueRkRawFile(demo_ctx->aiq_ctx, full_name);
                else
                    rk_aiq_uapi2_sysctl_enqueueRkRawFile((const rk_aiq_sys_ctx_t*)demo_ctx->camgroup_ctx, full_name);
                usleep(500000);
            } else if (demo_ctx->orpRawBufType == RK_AIQ_RAW_DATA) {
                enqueueRkRawBuf(demo_ctx, full_name);
            }
        }
        usleep(500000);
    }

    for (int32_t i = 0; i < RAWBUF_MAX_FRAME; i++) {
        if (demo_ctx->rawBufs[i].vaddr)
            free(demo_ctx->rawBufs[i].vaddr);
        demo_ctx->rawBufs[i].vaddr = NULL;
    }

    for (int i = 0; i < raw_flies_num;i++) {
       if (raw_files[i]) {
           free(raw_files[i]);
           raw_files[i] = NULL;
        }
    }
    demo_ctx->orpStopped = true;
    return 0;
}

static int query_ae_state(const rk_aiq_sys_ctx_t* ctx)
{
    XCamReturn ret = XCAM_RETURN_NO_ERROR;

#if defined(ISP_HW_V39) || defined(ISP_HW_V33)
    ae_api_queryInfo_t queryInfo;
    ret = rk_aiq_user_api2_ae_queryExpResInfo(ctx, &queryInfo);
    printf("ae IsConverged: %d\n", queryInfo.isConverged);
#else
    Uapi_ExpQueryInfo_t queryInfo;
    ret =  rk_aiq_user_api2_ae_queryExpResInfo(ctx, &queryInfo);
    printf("ae IsConverged: %d\n", queryInfo.IsConverged);
#endif

    return 0;
}

static void set_af_manual_meascfg(const rk_aiq_sys_ctx_t* ctx)
{
    rk_aiq_af_attrib_t attr;
    uint16_t gamma_y[RKAIQ_RAWAF_GAMMA_NUM] =
    {0, 45, 108, 179, 245, 344, 409, 459, 500, 567, 622, 676, 759, 833, 896, 962, 1023};
#ifndef ISP_HW_V33
    rk_aiq_user_api2_af_GetAttrib(ctx, &attr);
    attr.AfMode = RKAIQ_AF_MODE_FIXED;

    attr.manual_meascfg.contrast_af_en = 1;
    attr.manual_meascfg.rawaf_sel = 0; // normal = 0; hdr = 1

    attr.manual_meascfg.window_num = 2;
    attr.manual_meascfg.wina_h_offs = 2;
    attr.manual_meascfg.wina_v_offs = 2;
    attr.manual_meascfg.wina_h_size = 2580;
    attr.manual_meascfg.wina_v_size = 1935;

    attr.manual_meascfg.winb_h_offs = 1146;
    attr.manual_meascfg.winb_v_offs = 972;
    attr.manual_meascfg.winb_h_size = 300;
    attr.manual_meascfg.winb_v_size = 300;

    attr.manual_meascfg.gamma_flt_en = 1;
    memcpy(attr.manual_meascfg.gamma_y, gamma_y, RKAIQ_RAWAF_GAMMA_NUM * sizeof(uint16_t));

    attr.manual_meascfg.gaus_flt_en = 1;
    attr.manual_meascfg.gaus_h0 = 0x20;
    attr.manual_meascfg.gaus_h1 = 0x10;
    attr.manual_meascfg.gaus_h2 = 0x08;

    attr.manual_meascfg.afm_thres = 4;

    attr.manual_meascfg.lum_var_shift[0] = 0;
    attr.manual_meascfg.afm_var_shift[0] = 0;
    attr.manual_meascfg.lum_var_shift[1] = 4;
    attr.manual_meascfg.afm_var_shift[1] = 4;

    attr.manual_meascfg.sp_meas.enable = true;
    attr.manual_meascfg.sp_meas.ldg_xl = 10;
    attr.manual_meascfg.sp_meas.ldg_yl = 28;
    attr.manual_meascfg.sp_meas.ldg_kl = (255 - 28) * 256 / 45;
    attr.manual_meascfg.sp_meas.ldg_xh = 118;
    attr.manual_meascfg.sp_meas.ldg_yh = 8;
    attr.manual_meascfg.sp_meas.ldg_kh = (255 - 8) * 256 / 15;
    attr.manual_meascfg.sp_meas.highlight_th = 245;
    attr.manual_meascfg.sp_meas.highlight2_th = 200;
    rk_aiq_user_api2_af_SetAttrib(ctx, &attr);
#endif
}

static void print_af_stats(rk_aiq_isp_stats_t *stats_ref)
{
    if (stats_ref->frame_id % 30 != 0)
        return;

    printf("sharpness roia: 0x%llx-0x%08x roib: 0x%x-0x%08x\n",
           stats_ref->af_stats.roia_sharpness,
           stats_ref->af_stats.roia_luminance,
           stats_ref->af_stats.roib_sharpness,
           stats_ref->af_stats.roib_luminance);

    printf("global_sharpness\n");
    for (int i = 0; i < 15; i++) {
        for (int j = 0; j < 15; j++) {
            printf("0x%08x, ", stats_ref->af_stats.global_sharpness[15 * i + j]);
        }
        printf("\n");
    }
    printf("lowpass_fv4_4\n");
    for (int i = 0; i < 15; i++) {
        for (int j = 0; j < 15; j++) {
            printf("0x%08x, ", stats_ref->af_stats.lowpass_fv4_4[15 * i + j]);
        }
        printf("\n");
    }
    printf("lowpass_fv8_8\n");
    for (int i = 0; i < 15; i++) {
        for (int j = 0; j < 15; j++) {
            printf("0x%08x, ", stats_ref->af_stats.lowpass_fv8_8[15 * i + j]);
        }
        printf("\n");
    }
    printf("lowpass_highlht\n");
    for (int i = 0; i < 15; i++) {
        for (int j = 0; j < 15; j++) {
            printf("0x%08x, ", stats_ref->af_stats.lowpass_highlht[15 * i + j]);
        }
        printf("\n");
    }
    printf("lowpass_highlht2\n");
    for (int i = 0; i < 15; i++) {
        for (int j = 0; j < 15; j++) {
            printf("0x%08x, ", stats_ref->af_stats.lowpass_highlht2[15 * i + j]);
        }
        printf("\n");
    }
}


void release_buffer(void *addr) {
    // DBG("release buffer called: addr=%p\n", addr);
    if (addr) {
        pthread_mutex_lock(&g_main_ctx->mutex);
        for (int32_t i = 0; i < RAWBUF_MAX_FRAME; i++) {
            if (g_main_ctx->rawBufs[i].vaddr == addr) {
                list_add_tail(&g_main_ctx->rawBufs[i].list, &g_main_ctx->queue);
                break;
            }
        }
        pthread_mutex_unlock(&g_main_ctx->mutex);
    }
}

static void test_tuning_api(demo_context_t *ctx)
{
    /*   Sample code of API rk_aiq_uapi2_sysctl_tuning
     * This API replaces current iq params through JsonPatch.
     * 1. Must be called after Api rk_aiq_uapi2_sysctl_init, prefer to be
     * called before rk_aiq_uapi2_sysctl_prepare
     * 2. Notice that this API only replaces the current iq params in use, and
     * the iq file would not be modified.
     *    Supported path including:
     * path：/sensor_calib
     *       /module_calib
     *       And submodules in node 'scene_isp30' , such as
     *       /wb_v21  notice that not /main_scene/0/sbu_scene/0/wb_v21, cause
     *                there is no scene contex for in-use iq params.
     * 'path' could refer to iq json file
     * 3.
     *  3.1 Prefer to replace the all params of same iq node in one JsonPatch
     *  3.2 prefer to replace the params of diffrent iq node in separate JsonPatch
     * 4. JsonPatch string format:
     *    [// '[' start syntax
     *      {  // each 'op' embraced by '{}'
              "op": "replace", // Fixed syntax
              "path":          // node path in Json iq file
              "value":         // Note: All chidren's valuse should be specified for the 'path', otherwise those unspecified ones
                               //       may be uninitialzed.
     *      }, { //  ',' for next 'op'

     *      } // Note: no ',' for last 'op'
     *    ]// ']' end syntax
     */
    // example 1: replace sensor info
    // 1. Show how to repalce the non-leaf node "sensor_calib/resolution"
    //    values should be embraced by '{}' for non-leaf node, and all children should be set.
    // 2. Show how to replace the values for multiple sub nodes of same parent in one JsonPatch
    const char* json_sensor_str = " \n\
        [{ \n\
            \"op\":\"replace\", \n\
            \"path\": \"/sensor_calib/resolution\", \n\
            \"value\": \n\
            { \"width\": 2222, \"height\": 2160} \n\
        }, { \n\
            \"op\":\"replace\", \n\
            \"path\": \"/sensor_calib/CISFlip\", \n\
            \"value\": 6\n\
        }]";

    printf("%s\n", json_sensor_str);
    rk_aiq_uapi2_sysctl_tuning(ctx->aiq_ctx, (char*)json_sensor_str);

    // example 2: replace awb info
    // 1. Show how to replace the values for type array
    //    value shoulde be embraced by '[]' for type array, and the target
    //    length of the array should be unchanged.
    // 2. Show how to replace the value for one array item
    //    the path for array item is: array name/array index/
    const char* json_awb_str = " \n\
        [{ \n\
            \"op\":\"replace\", \n\
            \"path\": \"/wb_v21/autoExtPara/wbGainClip/cct\", \n\
            \"value\": \n\
            [100,200,300,40,50,60] \n\
        },{ \n\
            \"op\":\"replace\", \n\
            \"path\": \"/wb_v21/autoPara/lightSources/0/name\", \n\
            \"value\": \"aaaaaaaaa\" \n\
        }]";
    printf("%s\n", json_awb_str);
    rk_aiq_uapi2_sysctl_tuning(ctx->aiq_ctx, (char*)json_awb_str);

    printf("%s done ..\n", __func__);
}

static void rkisp_routine(demo_context_t *ctx)
{
    char sns_entity_name[64];
    rk_aiq_working_mode_t work_mode = RK_AIQ_WORKING_MODE_NORMAL;

    if (ctx->hdrmode == 2)
        work_mode = RK_AIQ_WORKING_MODE_ISP_HDR2;
    else if (ctx->hdrmode == 3)
        work_mode = RK_AIQ_WORKING_MODE_ISP_HDR3;

    printf("work_mode %d\n", work_mode);

    strcpy(sns_entity_name, rk_aiq_uapi2_sysctl_getBindedSnsEntNmByVd(get_dev_name(ctx)));
    printf("sns_entity_name:%s\n", sns_entity_name);
    sscanf(&sns_entity_name[6], "%s", ctx->sns_name);
    printf("sns_name:%s\n", ctx->sns_name);
    rk_aiq_static_info_t s_info;
    rk_aiq_uapi2_sysctl_getStaticMetas(sns_entity_name, &s_info);
    // check if hdr mode is supported
    if (!ctx->isOrp && work_mode != 0) {
        bool b_work_mode_supported = false;
        rk_aiq_sensor_info_t* sns_info = &s_info.sensor_info;
        for (int i = 0; i < SUPPORT_FMT_MAX; i++)
            // TODO, should decide the resolution firstly,
            // then check if the mode is supported on this
            // resolution
            if ((sns_info->support_fmt[i].hdr_mode == 5/*HDR_X2*/ &&
                    work_mode == RK_AIQ_WORKING_MODE_ISP_HDR2) ||
                    (sns_info->support_fmt[i].hdr_mode == 6/*HDR_X3*/ &&
                     work_mode == RK_AIQ_WORKING_MODE_ISP_HDR3)) {
                b_work_mode_supported = true;
                break;
            }

        if (!b_work_mode_supported) {
            printf("\nWARNING !!!"
                   "work mode %d is not supported, changed to normal !!!\n\n",
                   work_mode);
            work_mode = RK_AIQ_WORKING_MODE_NORMAL;
        }
    }

    printf("%s:-------- open output dev -------------\n", get_sensor_name(ctx));
    open_device(ctx);
    if (ctx->pponeframe)
        open_device_pp_oneframe(ctx);

    if (ctx->writeFile) {
        ctx->fp = fopen(ctx->out_file, "w+");
        if (ctx->fp == NULL) {
            ERR("%s: fopen output file %s failed!\n", get_sensor_name(ctx), ctx->out_file);
        }
    }

    if (ctx->rkaiq) {
        XCamReturn ret = XCAM_RETURN_NO_ERROR;
        if (work_mode == RK_AIQ_WORKING_MODE_NORMAL)
            ret = rk_aiq_uapi2_sysctl_preInit_scene(sns_entity_name, "normal", "day");
        else
            ret = rk_aiq_uapi2_sysctl_preInit_scene(sns_entity_name, "hdr", "day");
        if (ret < 0)
            ERR("%s: failed to set %s scene\n",
                get_sensor_name(ctx),
                work_mode == RK_AIQ_WORKING_MODE_NORMAL ? "normal" : "hdr");

        if (strlen(ctx->iqpath))
        {
            if (!ctx->camGroup)
                ctx->aiq_ctx = rk_aiq_uapi2_sysctl_init(sns_entity_name, ctx->iqpath, NULL, NULL);
            else {
                // create once for mulitple cams
                if (ctx->dev_using == 1) {
                    char sns_entity_name2[64] = {'\0'};
                    char sns_entity_name3[64] = {'\0'};
                    char sns_entity_name4[64] = {'\0'};
                    char sns_entity_name5[64] = {'\0'};
                    bool has_dev2 = false;
                    bool has_dev3 = false;
                    bool has_dev4 = false;
                    bool has_dev5 = false;
                    if (strlen(ctx->dev_name2)) {
                        strcpy(sns_entity_name2, rk_aiq_uapi2_sysctl_getBindedSnsEntNmByVd(ctx->dev_name2));
                        printf("sns_entity_name2:%s\n", sns_entity_name2);
                        //sscanf(&sns_entity_name2[6], "%s", ctx->sns_name);
                        //printf("sns_name2:%s\n", ctx->sns_name);
                        has_dev2 = true;
                    }
                    if (strlen(ctx->dev_name3)) {
                        strcpy(sns_entity_name3, rk_aiq_uapi2_sysctl_getBindedSnsEntNmByVd(ctx->dev_name3));
                        printf("sns_entity_name3:%s\n", sns_entity_name3);
                        //sscanf(&sns_entity_name2[6], "%s", ctx->sns_name);
                        //printf("sns_name2:%s\n", ctx->sns_name);
                        has_dev3 = true;
                    }
                    if (strlen(ctx->dev_name4)) {
                        strcpy(sns_entity_name4, rk_aiq_uapi2_sysctl_getBindedSnsEntNmByVd(ctx->dev_name4));
                        printf("sns_entity_name4:%s\n", sns_entity_name3);
                        //sscanf(&sns_entity_name2[6], "%s", ctx->sns_name);
                        //printf("sns_name2:%s\n", ctx->sns_name);
                        has_dev4 = true;
                    }
                    if (strlen(ctx->dev_name5)) {
                        strcpy(sns_entity_name5, rk_aiq_uapi2_sysctl_getBindedSnsEntNmByVd(ctx->dev_name5));
                        printf("sns_entity_name5:%s\n", sns_entity_name5);
                        //sscanf(&sns_entity_name2[6], "%s", ctx->sns_name);
                        //printf("sns_name2:%s\n", ctx->sns_name);
                        has_dev5 = true;
                    }

                    rk_aiq_camgroup_instance_cfg_t camgroup_cfg;
                    memset(&camgroup_cfg, 0, sizeof(camgroup_cfg));
                    camgroup_cfg.sns_num = 1;
                    if (has_dev2)
                        camgroup_cfg.sns_num++;
                    if (has_dev3)
                        camgroup_cfg.sns_num++;
                    if (has_dev4)
                        camgroup_cfg.sns_num++;
                    if (has_dev5)
                        camgroup_cfg.sns_num++;
                    camgroup_cfg.sns_ent_nm_array[0] = sns_entity_name;
                    if (has_dev2)
                        camgroup_cfg.sns_ent_nm_array[1] = sns_entity_name2;
                    if (has_dev3)
                        camgroup_cfg.sns_ent_nm_array[2] = sns_entity_name3;
                    if (has_dev4)
                        camgroup_cfg.sns_ent_nm_array[3] = sns_entity_name4;
                    if (has_dev5)
                        camgroup_cfg.sns_ent_nm_array[4] = sns_entity_name5;
                    camgroup_cfg.config_file_dir = ctx->iqpath;
                    camgroup_cfg.overlap_map_file = "srcOverlapMap.bin";
                    ctx->camgroup_ctx = rk_aiq_uapi2_camgroup_create(&camgroup_cfg);
                    if (!ctx->camgroup_ctx) {
                        printf("create camgroup ctx error !\n");
                        exit(1);
                    }
                }
            }
        } else {
            if (ctx->camGroup) {
                printf("error! should specify iq path !\n");
                exit(1);
            }
#ifndef ANDROID
			printf("===== ANDROID is no define=====\n");
            rk_aiq_uapi2_sysctl_preInit(sns_entity_name, RK_AIQ_WORKING_MODE_NORMAL, "ov5695_TongJu_CHT842-MD.xml");
            ctx->aiq_ctx = rk_aiq_uapi2_sysctl_init(sns_entity_name, "/oem/etc/iqfiles", NULL, NULL);
#else
            ctx->aiq_ctx = rk_aiq_uapi2_sysctl_init(sns_entity_name, "/data/etc/iqfiles", NULL, NULL);
#endif

        }
        if (ctx->aiq_ctx) {
            printf("%s:-------- init mipi tx/rx -------------\n", get_sensor_name(ctx));
            if (ctx->writeFileSync)
                rk_aiq_uapi2_debug_captureRawYuvSync(ctx->aiq_ctx, CAPTURE_RAW_AND_YUV_SYNC);

            if (ctx->isOrp) {
                rk_aiq_raw_prop_t prop;
                if (strcmp(ctx->orpRawFmt, "BA81") == 0)
                    prop.format = RK_PIX_FMT_SBGGR8;
                else if (strcmp(ctx->orpRawFmt, "GBRG") == 0)
                    prop.format = RK_PIX_FMT_SGBRG8;
                else if (strcmp(ctx->orpRawFmt, "RGGB") == 0)
                    prop.format = RK_PIX_FMT_SRGGB8;
                else if (strcmp(ctx->orpRawFmt, "GRBG") == 0)
                    prop.format = RK_PIX_FMT_SGRBG8;
                else if (strcmp(ctx->orpRawFmt, "BG10") == 0)
                    prop.format = RK_PIX_FMT_SBGGR10;
                else if (strcmp(ctx->orpRawFmt, "GB10") == 0)
                    prop.format = RK_PIX_FMT_SGBRG10;
                else if (strcmp(ctx->orpRawFmt, "RG10") == 0)
                    prop.format = RK_PIX_FMT_SRGGB10;
                else if (strcmp(ctx->orpRawFmt, "BA10") == 0)
                    prop.format = RK_PIX_FMT_SGRBG10;
                else if (strcmp(ctx->orpRawFmt, "BG12") == 0)
                    prop.format = RK_PIX_FMT_SBGGR12;
                else if (strcmp(ctx->orpRawFmt, "GB12") == 0)
                    prop.format = RK_PIX_FMT_SGBRG12;
                else if (strcmp(ctx->orpRawFmt, "RG12") == 0)
                    prop.format = RK_PIX_FMT_SRGGB12;
                else if (strcmp(ctx->orpRawFmt, "BA12") == 0)
                    prop.format = RK_PIX_FMT_SGRBG12;
                else if (strcmp(ctx->orpRawFmt, "BG14") == 0)
                    prop.format = RK_PIX_FMT_SBGGR14;
                else if (strcmp(ctx->orpRawFmt, "GB14") == 0)
                    prop.format = RK_PIX_FMT_SGBRG14;
                else if (strcmp(ctx->orpRawFmt, "RG14") == 0)
                    prop.format = RK_PIX_FMT_SRGGB14;
                else if (strcmp(ctx->orpRawFmt, "BA14") == 0)
                    prop.format = RK_PIX_FMT_SGRBG14;
                else if (strcmp(ctx->orpRawFmt, "BYR2") == 0)
                    prop.format = RK_PIX_FMT_SBGGR16;
                else if (strcmp(ctx->orpRawFmt, "GB16") == 0)
                    prop.format = RK_PIX_FMT_SGBRG16;
                else if (strcmp(ctx->orpRawFmt, "GR16") == 0)
                    prop.format = RK_PIX_FMT_SGRBG16;
                else if (strcmp(ctx->orpRawFmt, "RG16") == 0)
                    prop.format = RK_PIX_FMT_SRGGB16;
                else
                    prop.format = RK_PIX_FMT_SBGGR10;
                prop.frame_width = ctx->orpRawW;
                prop.frame_height = ctx->orpRawH;
                prop.rawbuf_type = ctx->orpRawBufType;
                rk_aiq_uapi2_sysctl_prepareRkRaw(ctx->aiq_ctx, prop);
            }

            XCamReturn ret = rk_aiq_uapi2_sysctl_prepare(ctx->aiq_ctx, ctx->width, ctx->height, work_mode);

            if (ret != XCAM_RETURN_NO_ERROR)
                ERR("%s:rk_aiq_uapi2_sysctl_prepare failed: %d\n", get_sensor_name(ctx), ret);
            else {
                ret = rk_aiq_uapi2_setMirrorFlip(ctx->aiq_ctx, false, false, 3);
                // Ignore failure

                if (ctx->isOrp) {
                    rk_aiq_uapi2_sysctl_registRkRawCb(ctx->aiq_ctx, release_buffer);
                }
                ret = rk_aiq_uapi2_sysctl_start(ctx->aiq_ctx );
                init_device(ctx);
                if (ctx->pponeframe)
                    init_device_pp_oneframe(ctx);
                if (ctx->ctl_type == TEST_CTL_TYPE_DEFAULT) {
                    start_capturing(ctx);
                }
                if (ctx->pponeframe)
                    start_capturing_pp_oneframe(ctx);
                printf("%s:-------- stream on mipi tx/rx -------------\n", get_sensor_name(ctx));

                if (ctx->ctl_type != TEST_CTL_TYPE_DEFAULT) {
                    static int test_ctl_cnts = 0;
restart:
                    ctx->frame_count = 60;
                    start_capturing(ctx);
                    while ((ctx->frame_count-- > 0))
                        read_frame(ctx);
                    stop_capturing(ctx);
                    printf("+++++++ TEST SYSCTL COUNTS %d ++++++++++++ \n", test_ctl_cnts++);
                    printf("aiq stop .....\n");
                    rk_aiq_uapi2_sysctl_stop(ctx->aiq_ctx, false);
                    if (ctx->ctl_type == TEST_CTL_TYPE_REPEAT_INIT_PREPARE_START_STOP_DEINIT) {
                        printf("aiq deinit .....\n");
                        rk_aiq_uapi2_sysctl_deinit(ctx->aiq_ctx);
                        printf("aiq init .....\n");
                        if (work_mode == RK_AIQ_WORKING_MODE_NORMAL) {
                            //ret = rk_aiq_uapi2_sysctl_preInit_scene(sns_entity_name, "normal", "day");
                            ret = rk_aiq_uapi2_sysctl_preInit_scene(sns_entity_name, "hdr", "day");
                            if (ctx->hdrmode == 2)
                                work_mode = RK_AIQ_WORKING_MODE_ISP_HDR2;
                            else if (ctx->hdrmode == 3)
                                work_mode = RK_AIQ_WORKING_MODE_ISP_HDR3;
                        } else {
                            //ret = rk_aiq_uapi2_sysctl_preInit_scene(sns_entity_name, "hdr", "day");
                            ret = rk_aiq_uapi2_sysctl_preInit_scene(sns_entity_name, "normal", "day");
                            work_mode = RK_AIQ_WORKING_MODE_NORMAL;
                        }
                        if (ret < 0)
                            ERR("%s: failed to set %s scene\n",
                                get_sensor_name(ctx),
                                work_mode == RK_AIQ_WORKING_MODE_NORMAL ? "normal" : "hdr");
                        ctx->aiq_ctx = rk_aiq_uapi2_sysctl_init(sns_entity_name, ctx->iqpath, NULL, NULL);
                        printf("aiq prepare .....\n");
                        XCamReturn ret = rk_aiq_uapi2_sysctl_prepare(ctx->aiq_ctx, ctx->width, ctx->height, work_mode);
                    } else if (ctx->ctl_type == TEST_CTL_TYPE_REPEAT_PREPARE_START_STOP) {
                        printf("aiq prepare .....\n");
                        XCamReturn ret = rk_aiq_uapi2_sysctl_prepare(ctx->aiq_ctx, ctx->width, ctx->height, work_mode);
                    } else if (ctx->ctl_type == TEST_CTL_TYPE_REPEAT_START_STOP) {
                        // do nothing
                    }
                    printf("aiq start .....\n");
                    ret = rk_aiq_uapi2_sysctl_start(ctx->aiq_ctx );
                    printf("aiq restart .....\n");
                    goto restart;
                }
            }

        } else if (ctx->camgroup_ctx) {
            // only do once for cam group
            if (ctx->dev_using == 1) {
                rk_aiq_camgroup_camInfos_t camInfos;
                memset(&camInfos, 0, sizeof(camInfos));
                if (rk_aiq_uapi2_camgroup_getCamInfos((rk_aiq_camgroup_ctx_t *)ctx->camgroup_ctx, &camInfos) == XCAM_RETURN_NO_ERROR) {
                    for (int i = 0; i < camInfos.valid_sns_num; i++) {
                        rk_aiq_sys_ctx_t* aiq_ctx = NULL;
                        aiq_ctx = rk_aiq_uapi2_camgroup_getAiqCtxBySnsNm((rk_aiq_camgroup_ctx_t *)ctx->camgroup_ctx, camInfos.sns_ent_nm[i]);
                        if (!aiq_ctx)
                            continue;

                        printf("aiq_ctx sns name: %s, camPhyId %d\n",
                               camInfos.sns_ent_nm[i], camInfos.sns_camPhyId[i]);
                        rk_aiq_user_otp_info_t otp_info = {};
                        otp_info.otp_awb.flag = true;
                        if (i == 0) {
                            otp_info.otp_awb.r_value = 548;
                            otp_info.otp_awb.b_value = 521;
                            otp_info.otp_awb.gr_value = 1021;
                            otp_info.otp_awb.gb_value = -1;
                            otp_info.otp_awb.golden_r_value = 532;
                            otp_info.otp_awb.golden_b_value = 529;
                            otp_info.otp_awb.golden_gr_value = 1020;
                            otp_info.otp_awb.golden_gb_value = -1;
                        } else {
                            otp_info.otp_awb.r_value = 1;
                            otp_info.otp_awb.b_value = 1;
                            otp_info.otp_awb.gr_value = 1;
                            otp_info.otp_awb.gb_value = -1;
                            otp_info.otp_awb.golden_r_value = 1;
                            otp_info.otp_awb.golden_b_value = 1;
                            otp_info.otp_awb.golden_gr_value = 1;
                            otp_info.otp_awb.golden_gb_value = -1;
                        }

                        if (rk_aiq_uapi2_sysctl_setUserOtpInfo(aiq_ctx, otp_info) != 0) {
                            printf("Failed to set User Otp\n");
                        }
                    }

                    if (ctx->isOrp) {
                        rk_aiq_raw_prop_t prop;
                        if (strcmp(ctx->orpRawFmt, "BA81") == 0)
                            prop.format = RK_PIX_FMT_SBGGR8;
                        else if (strcmp(ctx->orpRawFmt, "GBRG") == 0)
                            prop.format = RK_PIX_FMT_SGBRG8;
                        else if (strcmp(ctx->orpRawFmt, "RGGB") == 0)
                            prop.format = RK_PIX_FMT_SRGGB8;
                        else if (strcmp(ctx->orpRawFmt, "GRBG") == 0)
                            prop.format = RK_PIX_FMT_SGRBG8;
                        else if (strcmp(ctx->orpRawFmt, "BG10") == 0)
                            prop.format = RK_PIX_FMT_SBGGR10;
                        else if (strcmp(ctx->orpRawFmt, "GB10") == 0)
                            prop.format = RK_PIX_FMT_SGBRG10;
                        else if (strcmp(ctx->orpRawFmt, "RG10") == 0)
                            prop.format = RK_PIX_FMT_SRGGB10;
                        else if (strcmp(ctx->orpRawFmt, "BA10") == 0)
                            prop.format = RK_PIX_FMT_SGRBG10;
                        else if (strcmp(ctx->orpRawFmt, "BG12") == 0)
                            prop.format = RK_PIX_FMT_SBGGR12;
                        else if (strcmp(ctx->orpRawFmt, "GB12") == 0)
                            prop.format = RK_PIX_FMT_SGBRG12;
                        else if (strcmp(ctx->orpRawFmt, "RG12") == 0)
                            prop.format = RK_PIX_FMT_SRGGB12;
                        else if (strcmp(ctx->orpRawFmt, "BA12") == 0)
                            prop.format = RK_PIX_FMT_SGRBG12;
                        else if (strcmp(ctx->orpRawFmt, "BG14") == 0)
                            prop.format = RK_PIX_FMT_SBGGR14;
                        else if (strcmp(ctx->orpRawFmt, "GB14") == 0)
                            prop.format = RK_PIX_FMT_SGBRG14;
                        else if (strcmp(ctx->orpRawFmt, "RG14") == 0)
                            prop.format = RK_PIX_FMT_SRGGB14;
                        else if (strcmp(ctx->orpRawFmt, "BA14") == 0)
                            prop.format = RK_PIX_FMT_SGRBG14;
                        else if (strcmp(ctx->orpRawFmt, "BYR2") == 0)
                            prop.format = RK_PIX_FMT_SBGGR16;
                        else if (strcmp(ctx->orpRawFmt, "GB16") == 0)
                            prop.format = RK_PIX_FMT_SGBRG16;
                        else if (strcmp(ctx->orpRawFmt, "GR16") == 0)
                            prop.format = RK_PIX_FMT_SGRBG16;
                        else if (strcmp(ctx->orpRawFmt, "RG16") == 0)
                            prop.format = RK_PIX_FMT_SRGGB16;
                        else
                            prop.format = RK_PIX_FMT_SBGGR10;
                        prop.frame_width = ctx->orpRawW;
                        prop.frame_height = ctx->orpRawH;
                        prop.rawbuf_type = ctx->orpRawBufType;
                        rk_aiq_uapi2_sysctl_prepareRkRaw((rk_aiq_sys_ctx_t *)ctx->camgroup_ctx, prop);
                    }
                }

                XCamReturn ret = rk_aiq_uapi2_camgroup_prepare(ctx->camgroup_ctx, work_mode);

                if (ret != XCAM_RETURN_NO_ERROR)
                    ERR("%s:rk_aiq_uapi2_camgroup_prepare failed: %d\n", get_sensor_name(ctx), ret);
                else {

                    ret = rk_aiq_uapi2_camgroup_start(ctx->camgroup_ctx);
                }
            }
            init_device(ctx);
            start_capturing(ctx);
        }
    }
    else {
        init_device(ctx);
        if (ctx->pponeframe)
            init_device_pp_oneframe(ctx);
        start_capturing(ctx);
        if (ctx->pponeframe)
            start_capturing_pp_oneframe(ctx);
    }
}

static void* others_thread(void* args) {
    pthread_detach (pthread_self());
    demo_context_t* ctx = (demo_context_t*) args;
    rkisp_routine(ctx);
    mainloop(ctx);
    deinit(ctx);
    return 0;
}

#ifdef CONFIG_MPI

void VencCropFrame(TEST_VENC_CTX_S * venc_ctx)
{
	static unsigned int index = 1;

	//TEST_VI_CTX_S *ctx = reinterpret_cast<TEST_VI_CTX_S *>(vctx);
	VENC_CHN_PARAM_S        stParam;

	memset(&stParam, 0, sizeof(VENC_CHN_PARAM_S));

	static unsigned int calX = 0;
	static unsigned int calY = 0;

	RK_MPI_VENC_GetChnParam(venc_ctx->stVencCfg[1].s32ChnId, &stParam);

	stParam.stCropCfg.enCropType = VENC_CROP_ONLY;
    //stParam.stCropCfg.stCropRect.s32X = 960+2*index;
    //stParam.stCropCfg.stCropRect.s32Y = 540+2*index;
    stParam.stCropCfg.stCropRect.s32X = calX;
    stParam.stCropCfg.stCropRect.s32Y = calY;
	stParam.stCropCfg.stCropRect.u32Width = 1920;
    stParam.stCropCfg.stCropRect.u32Height = 1080;

	RK_MPI_VENC_SetChnParam(venc_ctx->stVencCfg[1].s32ChnId, &stParam);

	index++;

	if ((calX < 1920) && (calY == 0))
		calX += 2;
	else if ((calX == 1920) && (calY < 1080))
		calY += 1;
	else if ((calY == 1080) && (calX <= 1920) && (calX > 0))
		calX -= 2;
	else if ((calX == 0) && (calY <= 1080))
		calY -= 1;
}

static RK_U64 GetNowUs() {
    struct timespec time = {0, 0};
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (RK_U64)time.tv_sec * 1000000 + (RK_U64)time.tv_nsec / 1000; /* microseconds */
}

static void * VencChnGetFrame(void *arg) {
    pthread_detach (pthread_self());
    RK_S32 i, s32Ret;
    int loopCnt = 0;
    RK_S32 waitTime = -1;
    void *pData = RK_NULL;
    TEST_VENC_CTX_S *venc_ctx = (TEST_VENC_CTX_S*)arg;
    RK_S32 u32DstCount = ((venc_ctx->enMode == TEST_VI_MODE_BIND_VENC_MULTI) ? 2 : 1);
	
    while (loopCnt < venc_ctx->loopCountSet) {
		//printf("line:%d  loopCountSet: %u\n", __LINE__, loopCnt);
		VencCropFrame(venc_ctx);

        for (i = 0; i < u32DstCount; i++) {

            s32Ret = RK_MPI_VENC_GetStream(venc_ctx->stVencCfg[i].s32ChnId, &venc_ctx->stFrame[i], -1);
            if (s32Ret == RK_SUCCESS) {
                if (venc_ctx->stVencCfg[i].bOutDebugCfg) {
                    pData = RK_MPI_MB_Handle2VirAddr(venc_ctx->stFrame[i].pstPack->pMbBlk);
                    fwrite(pData, 1, venc_ctx->stFrame[i].pstPack->u32Len, venc_ctx->stVencCfg[i].fp);
                    fflush(venc_ctx->stVencCfg[i].fp);
                }
                RK_U64 nowUs = GetNowUs();

                /*printf("chn:%d, loopCount:%d enc->seq:%d wd:%d pts=%lld delay=%lldus\n", i, loopCnt,
                         venc_ctx->stFrame[i].u32Seq, venc_ctx->stFrame[i].pstPack->u32Len,
                         venc_ctx->stFrame[i].pstPack->u64PTS,
                         nowUs - venc_ctx->stFrame[i].pstPack->u64PTS);*/
                s32Ret = RK_MPI_VENC_ReleaseStream(venc_ctx->stVencCfg[i].s32ChnId, &venc_ctx->stFrame[i]);
                if (s32Ret != RK_SUCCESS) {
                    printf("RK_MPI_VENC_ReleaseStream fail %x", s32Ret);
                }
            } else {
                printf("RK_MPI_VENC_GetFrame fail %x", s32Ret);
            }
        } 
		loopCnt++;
    }
	return 0;
}


static RK_U32 unit_test_get_size(TEST_VENC_CTX_S *venc_ctx) {
    RK_S32 s32Ret = RK_SUCCESS;
    PIC_BUF_ATTR_S stPicBufAttr;
    MB_PIC_CAL_S   stMbPicCalResult;

    if (venc_ctx->u32SrcVirWidth == 0) {
        venc_ctx->u32SrcVirWidth = venc_ctx->width;
    }
    if (venc_ctx->u32SrcVirHeight == 0) {
        venc_ctx->u32SrcVirHeight = venc_ctx->height;
    }

	//printf("=====venc_ctx u32SrcVirWidth=%d, u32SrcVirHeight=%d =====\n", venc_ctx->u32SrcVirWidth, venc_ctx->u32SrcVirHeight);
    stPicBufAttr.u32Width = venc_ctx->u32SrcVirWidth;
    stPicBufAttr.u32Height = venc_ctx->u32SrcVirHeight;
    stPicBufAttr.enPixelFormat = (PIXEL_FORMAT_E)venc_ctx->stChnAttr.enPixelFormat;
    stPicBufAttr.enCompMode = (COMPRESS_MODE_E)venc_ctx->enCompressMode;
    s32Ret = RK_MPI_CAL_COMM_GetPicBufferSize(&stPicBufAttr, &stMbPicCalResult);
    if (s32Ret != RK_SUCCESS) {
        printf("=====get picture buffer size failed. err 0x%x=====\n", s32Ret);
        return s32Ret;
    }

    return stMbPicCalResult.u32MBSize;
}

static RK_U32 creat_mbBlk(TEST_VENC_CTX_S *venc_ctx)
{
	
    RK_S32 s32Ret, size = 0;
    MB_POOL_CONFIG_S stMbPoolCfg;
    memset(&stMbPoolCfg, 0, sizeof(MB_POOL_CONFIG_S));

    venc_ctx->u32SrcSize = unit_test_get_size(venc_ctx);

	stMbPoolCfg.u64MBSize = venc_ctx->u32SrcSize;
    stMbPoolCfg.u32MBCnt = 4;
    stMbPoolCfg.enAllocType = MB_ALLOC_TYPE_DMA;
    venc_ctx->stPool = RK_MPI_MB_CreatePool(&stMbPoolCfg);
	if (venc_ctx->stPool == MB_INVALID_POOLID)
	{
		printf("=====venc_ctx stPool create failed!!=====\n");
		return -1;
	}
	//else
		//printf("=====in Pool id is %d=====\n ", venc_ctx->stPool);

	venc_ctx->stViFrame.stVFrame.pMbBlk = RK_MPI_MB_GetMB(venc_ctx->stPool, venc_ctx->u32SrcSize, RK_TRUE);
	if (venc_ctx->stViFrame.stVFrame.pMbBlk == MB_INVALID_HANDLE)
	{
		printf("=====stViFrame get pMbBlk fialed!!=====\n");
		s32Ret = RK_MPI_MB_ReleaseMB(venc_ctx->stViFrame.stVFrame.pMbBlk);
        if (s32Ret != RK_SUCCESS)
                RK_LOGE("RK_MPI_MP_ReleaseMB fail %x", s32Ret);
        else
                RK_LOGD("RK_MPI_MP_ReleaseMB OK");

		return -1;
	}
	else
	{
		size = RK_MPI_MB_GetSize(venc_ctx->stViFrame.stVFrame.pMbBlk);
		//printf("=====stViFrame get pMbBlk is %x, size is %d=====\n ", venc_ctx->stViFrame.stVFrame.pMbBlk, s32Ret);
	}
	return RK_SUCCESS;
}


static void init_venc_cts_s(demo_context_t *main_ctx)
{
	TEST_VENC_CTX_S* venc_ctx = &main_ctx->venc_ctx;
    memset(venc_ctx, 0, sizeof(TEST_VENC_CTX_S));
    venc_ctx->enCompressMode = COMPRESS_MODE_NONE;
    venc_ctx->bRefBufShare = RK_FALSE;
    venc_ctx->u32DeBreath = 0;
    venc_ctx->u32BitRateKb = 10 * 1024;
    venc_ctx->u32BitRateKbMin = 10 * 1024;
    venc_ctx->u32BitRateKbMax = 10 * 1024;
    venc_ctx->u32GopSize = 60;
    venc_ctx->maxWidth = 0;
    venc_ctx->maxHeight = 0;
	venc_ctx->width = 3840;
	venc_ctx->height = 2160;
	venc_ctx->channelId = 0;
	venc_ctx->devId = 0;
	venc_ctx->bSvc = RK_FALSE;
	venc_ctx->pipeId = venc_ctx->devId;
	venc_ctx->enMode = TEST_VI_MODE_BIND_VENC_MULTI;
	venc_ctx->loopCountSet = main_ctx->frame_count;
	venc_ctx->u32DstCodec = RK_VIDEO_ID_HEVC;
	venc_ctx->stDebugFile.bCfg = RK_TRUE;
    venc_ctx->stChnAttr.stIspOpt.enCaptureType = VI_V4L2_CAPTURE_TYPE_VIDEO_CAPTURE;
    venc_ctx->stChnAttr.enPixelFormat = RK_FMT_YUV420SP;
	venc_ctx->stChnAttr.stIspOpt.enMemoryType = VI_V4L2_MEMORY_TYPE_DMABUF;
	venc_ctx->stChnAttr.u32Depth = 1;
	venc_ctx->stChnAttr.stIspOpt.u32BufCount = 8; 
	venc_ctx->stChnAttr.stFrameRate.s32SrcFrameRate = 60;
	venc_ctx->stChnAttr.stFrameRate.s32DstFrameRate = 60;

	//Init Frame info.
	venc_ctx->stViFrame.stVFrame.pMbBlk = NULL;
    venc_ctx->stViFrame.stVFrame.u32Width = venc_ctx->width;
    venc_ctx->stViFrame.stVFrame.u32Height = venc_ctx->height;
    venc_ctx->stViFrame.stVFrame.u32VirWidth = venc_ctx->width;
    venc_ctx->stViFrame.stVFrame.u32VirHeight = venc_ctx->height;
}

void init_venc_cfg(TEST_VENC_CTX_S *ctx, RK_U32 u32Ch, RK_CODEC_ID_E enType) {
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.enType = enType;
    ctx->stVencCfg[u32Ch].s32ChnId = ctx->vencChId + u32Ch;
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.enPixelFormat = ctx->stChnAttr.enPixelFormat;
    if (ctx->bSvc) {
		if (12 == ctx->u32DstCodec) {
			ctx->stVencCfg[u32Ch].stAttr.stRcAttr.enRcMode = VENC_RC_MODE_H265VBR;
		} else {
			ctx->stVencCfg[u32Ch].stAttr.stRcAttr.enRcMode = VENC_RC_MODE_H264VBR;
		}
        ctx->stVencCfg[u32Ch].stAttr.stRcAttr.stH264Vbr.u32BitRate = ctx->u32BitRateKb;
        ctx->stVencCfg[u32Ch].stAttr.stRcAttr.stH264Vbr.u32MinBitRate = ctx->u32BitRateKbMin;
        ctx->stVencCfg[u32Ch].stAttr.stRcAttr.stH264Vbr.u32MaxBitRate = ctx->u32BitRateKbMax;
    } else {
		if (12 == ctx->u32DstCodec) {
			ctx->stVencCfg[u32Ch].stAttr.stRcAttr.enRcMode = VENC_RC_MODE_H265CBR;
		} else {
			ctx->stVencCfg[u32Ch].stAttr.stRcAttr.enRcMode = VENC_RC_MODE_H264CBR;
		}
        ctx->stVencCfg[u32Ch].stAttr.stRcAttr.stH264Cbr.u32BitRate = ctx->u32BitRateKb;
    }
    ctx->stVencCfg[u32Ch].stAttr.stRcAttr.stH264Cbr.u32Gop = ctx->u32GopSize;
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.u32MaxPicWidth = ctx->maxWidth;
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.u32MaxPicHeight = ctx->maxHeight;
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.u32PicWidth = ctx->width;
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.u32PicHeight = ctx->height;
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.u32VirWidth = ctx->width;
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.u32VirHeight = ctx->height;
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.u32StreamBufCnt = 5;
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.u32BufSize = ctx->maxWidth * ctx->maxHeight / 2;
    ctx->stVencCfg[u32Ch].stAttr.stGopAttr.u32MaxLtrCount = 1;
}

static RK_S32 create_venc(TEST_VENC_CTX_S *ctx, RK_U32 u32Ch) {
    VENC_RECV_PIC_PARAM_S stRecvParam;
    VENC_CHN_BUF_WRAP_S stVencChnBufWrap;
    VENC_CHN_REF_BUF_SHARE_S stVencChnRefBufShare;
	VENC_CHN_PARAM_S        stParam;

    memset(&stVencChnBufWrap, 0, sizeof(stVencChnBufWrap));
    stVencChnBufWrap.bEnable = ctx->stChnWrap.bEnable;
    stVencChnBufWrap.u32BufLine = ctx->stChnWrap.u32BufLine;

    memset(&stVencChnRefBufShare, 0, sizeof(VENC_CHN_REF_BUF_SHARE_S));
    stVencChnRefBufShare.bEnable = ctx->bRefBufShare;

    //stRecvParam.s32RecvPicNum = ctx->loopCountSet;
    stRecvParam.s32RecvPicNum = -1;
    RK_MPI_VENC_CreateChn(ctx->stVencCfg[u32Ch].s32ChnId, &ctx->stVencCfg[u32Ch].stAttr);
    RK_MPI_VENC_SetChnBufWrapAttr(ctx->stVencCfg[u32Ch].s32ChnId, &stVencChnBufWrap);
    RK_MPI_VENC_SetChnRefBufShareAttr(ctx->stVencCfg[u32Ch].s32ChnId, &stVencChnRefBufShare);

    if (ctx->u32DeBreath > 0) {
        VENC_DEBREATHEFFECT_S stDeBreathEffect;
        memset(&stDeBreathEffect, 0, sizeof(stDeBreathEffect));
        stDeBreathEffect.bEnable = RK_TRUE;
        stDeBreathEffect.s32Strength1 = ctx->u32DeBreath;
        RK_MPI_VENC_SetDeBreathEffect(ctx->stVencCfg[u32Ch].s32ChnId, &stDeBreathEffect);
    }

    if (ctx->bSvc)
        RK_MPI_VENC_EnableSvc(ctx->stVencCfg[u32Ch].s32ChnId, ctx->bSvc);

	memset(&stParam, 0, sizeof(VENC_CHN_PARAM_S));
	RK_MPI_VENC_GetChnParam(ctx->stVencCfg[u32Ch].s32ChnId, &stParam);

    stParam.stFrameRate.bEnable = RK_TRUE;
    stParam.stFrameRate.s32SrcFrmRateNum = 30;
    stParam.stFrameRate.s32SrcFrmRateDen = 1;
    stParam.stFrameRate.s32DstFrmRateNum = 30;
    stParam.stFrameRate.s32DstFrmRateDen = 1;

	RK_MPI_VENC_SetChnParam(ctx->stVencCfg[u32Ch].s32ChnId, &stParam);
	

    RK_MPI_VENC_StartRecvFrame(ctx->stVencCfg[u32Ch].s32ChnId, &stRecvParam);

    return RK_SUCCESS;
}


static int init_venc(TEST_VENC_CTX_S* venc_ctx)
{
    RK_S32	s32Ret = RK_SUCCESS, i;
    if (venc_ctx->stDebugFile.bCfg) {
        venc_ctx->stVencCfg[0].bOutDebugCfg = venc_ctx->stDebugFile.bCfg;
        venc_ctx->stVencCfg[1].bOutDebugCfg = venc_ctx->stDebugFile.bCfg;
        if (venc_ctx->pSavePath)
            memcpy(&venc_ctx->stDebugFile.aFilePath, venc_ctx->pSavePath, strlen(venc_ctx->pSavePath));
        else
            memcpy(&venc_ctx->stDebugFile.aFilePath, "/data/", strlen("/data/"));
        snprintf(venc_ctx->stDebugFile.aFileName, MAX_VI_FILE_PATH_LEN,
                 "test_%d_%d_%d.bin", venc_ctx->devId,venc_ctx->pipeId, venc_ctx->channelId);
    }		

    for (i = 0; i < TEST_VENC_MAX; i++) {
        if (venc_ctx->stVencCfg[i].bOutDebugCfg) {			
            char name[256] = {0};
            snprintf(venc_ctx->stVencCfg[i].dstFileName, sizeof(venc_ctx->stVencCfg[i].dstFileName),
                   "venc_%d_%s.h265", i, i==0? "4K60":"1080P60");
            snprintf(name, sizeof(name), "/%s/%s",
                     venc_ctx->stDebugFile.aFilePath, venc_ctx->stVencCfg[i].dstFileName);
            venc_ctx->stVencCfg[i].fp = fopen(name, "wb");
            if (venc_ctx->stVencCfg[i].fp == RK_NULL) {
                RK_LOGE("chn %d can't open file %s in get picture thread!\n", i, name);
                return -1;
            }
        }
    }

    RK_U32 u32DstCount = ((venc_ctx->enMode == TEST_VI_MODE_BIND_VENC_MULTI) ? 2 : 1);
	for (i = 0; i < u32DstCount; i++) {
        // venc  init and create
		init_venc_cfg(venc_ctx, i, (RK_CODEC_ID_E)venc_ctx->u32DstCodec);
        s32Ret = create_venc(venc_ctx, venc_ctx->stVencCfg[i].s32ChnId);
        if (s32Ret != RK_SUCCESS) {
            RK_LOGE("create %d ch venc failed", venc_ctx->stVencCfg[i].s32ChnId);
            return s32Ret;
		}
        venc_ctx->stFrame[i].pstPack = reinterpret_cast<VENC_PACK_S *>(malloc(sizeof(VENC_PACK_S))); //??
	}

	return RK_SUCCESS;
}
#endif

int main(int argc, char **argv)
{
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGQUIT);
    pthread_sigmask(SIG_BLOCK, &mask, NULL);

    struct sigaction new_action, old_action;
    new_action.sa_handler = signal_handle;
    sigemptyset (&new_action.sa_mask);
    new_action.sa_flags = 0;
    sigaction (SIGINT, NULL, &old_action);
    if (old_action.sa_handler != SIG_IGN)
        sigaction (SIGINT, &new_action, NULL);
    sigaction (SIGQUIT, NULL, &old_action);
    if (old_action.sa_handler != SIG_IGN)
        sigaction (SIGQUIT, &new_action, NULL);
    sigaction (SIGTERM, NULL, &old_action);
    if (old_action.sa_handler != SIG_IGN)
        sigaction (SIGTERM, &new_action, NULL);

    demo_context_t main_ctx = {
        .out_file = {'\0'},
        .dev_name = {'\0'},
        .sns_name = {'\0'},
        .dev_using = 1,
        .width = 3840,
        .height = 2160,
        .format = V4L2_PIX_FMT_NV12,
        .fd = -1,
        .buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .buffers = NULL,
        .n_buffers = 0,
        .frame_count = 500,
        .fp = NULL,
        .aiq_ctx = NULL,
        .camgroup_ctx = NULL,
        .vop = 0,
        .rkaiq = 0,
        .writeFile = 0,
        .writeFileSync = 0,
        .pponeframe = 0,
        .hdrmode = 0,
        .limit_range = 0,
        .fd_pp_input = -1,
        .fd_isp_mp = -1,
        .buffers_mp = NULL,
        .outputCnt = 3,
        .skipCnt = 30,
        .use_poll = false,
        .yuv_dir_path = {'\0'}, ._is_yuv_dir_exist = false,
        .capture_yuv_num = 0,
        .is_capture_yuv = false,
        .ctl_type = TEST_CTL_TYPE_DEFAULT,
        .iqpath = {'\0'},
        .orppath = {'\0'},
        .orpRawW = 0,
        .orpRawH = 0,
        .orpRawFmt = {'\0'},
        .orpRawBufType = RK_AIQ_RAW_FILE,
        .isOrp = false,
        .orpStop = false,
        .orpStopped = false,
        .camGroup = false,
    };

	pthread_mutex_init(&main_ctx.mutex, NULL);
    INIT_LIST_HEAD(&main_ctx.queue);
    for (int32_t i = 0; i < RAWBUF_MAX_FRAME; i++)
        main_ctx.rawBufs[i].vaddr = NULL;

    parse_args(argc, argv, &main_ctx);

#ifdef CONFIG_MPI
	int s32Ret;
	init_venc_cts_s(&main_ctx);

	if (RK_MPI_SYS_Init() != RK_SUCCESS)
	{
        printf("rk mpi sys init fail!\n");
        goto __FAILED;
    }

	if (creat_mbBlk(&main_ctx.venc_ctx) != RK_SUCCESS)
	{
        printf("rk mpi creat mbBlk fail!\n");
		RK_MPI_MB_ReleaseMB(&main_ctx.venc_ctx.stViFrame.stVFrame.pMbBlk);
        goto __FAILED;
	}

	if (init_venc(&main_ctx.venc_ctx) != RK_SUCCESS)
	{
        printf("rk mpi venc init fail!\n");
		RK_MPI_MB_ReleaseMB(&main_ctx.venc_ctx.stViFrame.stVFrame.pMbBlk);
        goto __FAILED;
	}


	pthread_t venc_getframe_thread;
    pthread_create(&venc_getframe_thread, RK_NULL, VencChnGetFrame, (void *)&main_ctx.venc_ctx);
#endif

#if ISPDEMO_ENABLE_DRM
    if (main_ctx.vop) {

#if ISPDEMO_ENABLE_RGA
        if (strlen(main_ctx.dev_name) && strlen(main_ctx.dev_name2)) {
            if (display_init(720, 1280) < 0) {
                printf("display_init failed\n");
            }
        } else {
#else
        {
#endif
            int crtc_num = 0;
            if (main_ctx.vop == DEMO_DISPLAY_TO_HDMI)
                crtc_num = 0;
            else
                crtc_num = 1;

            if (initDrmDsp(crtc_num) < 0) {
                printf("initDrmDsp failed\n");
            }
        }
    }
#endif

    rkisp_routine(&main_ctx);
    g_main_ctx = &main_ctx;

#ifdef ISPFEC_API
    g_ispfec_cfg.in_width     = main_ctx.width;
    g_ispfec_cfg.in_height    = main_ctx.height;
    g_ispfec_cfg.out_width     = main_ctx.width;
    g_ispfec_cfg.out_height    = main_ctx.height;
    g_ispfec_cfg.in_fourcc = 0;
    g_ispfec_cfg.out_fourcc = 0;

#if 0
    g_ispfec_cfg.mesh_upd_mode = RK_ISPFEC_UPDATE_MESH_FROM_FILE;
    strcpy(g_ispfec_cfg.u.mesh_file_path, "/etc/iqfiles/FEC_mesh_3840_2160_imx415_3.6mm/");
    strcpy(g_ispfec_cfg.mesh_xint.mesh_file, "meshxi_level0.bin");
    strcpy(g_ispfec_cfg.mesh_xfra.mesh_file, "meshxf_level0.bin");
    strcpy(g_ispfec_cfg.mesh_yint.mesh_file, "meshyi_level0.bin");
    strcpy(g_ispfec_cfg.mesh_yfra.mesh_file, "meshyf_level0.bin");
#else
    g_ispfec_cfg.mesh_upd_mode = RK_ISPFEC_UPDATE_MESH_ONLINE;
    g_ispfec_cfg.u.mesh_online.light_center[0] = 1990.17680889431;
    g_ispfec_cfg.u.mesh_online.light_center[1] = 1140.37391560139;
    g_ispfec_cfg.u.mesh_online.coeff[0] = -2564.84884491608;
    g_ispfec_cfg.u.mesh_online.coeff[1] = 0.000506146930962507;
    g_ispfec_cfg.u.mesh_online.coeff[2] = -2.9506485660338e-007;
    g_ispfec_cfg.u.mesh_online.coeff[3] = 9.256653307e-011;
    g_ispfec_cfg.u.mesh_online.correct_level = 250;
    g_ispfec_cfg.u.mesh_online.direction = RK_ISPFEC_CORRECT_DIRECTION_Y;
    g_ispfec_cfg.u.mesh_online.style = RK_ISPFEC_KEEP_ASPECT_RATIO_REDUCE_FOV;
#endif
    init_ispfec_bufs(&g_ispfec_cfg);
    g_ispfec_ctx = rk_ispfec_api_init(&g_ispfec_cfg);
#endif

    pthread_sigmask(SIG_UNBLOCK, &mask, NULL);

    mainloop(&main_ctx);
    if (main_ctx.isOrp) {
        main_ctx.orpStop = true;
        while (!main_ctx.orpStopped) {
            printf("wait orp stopped ... \n");
            usleep(500000);
        }
    }
    deinit(&main_ctx);

#if ISPDEMO_ENABLE_RGA && ISPDEMO_ENABLE_DRM
    if (strlen(main_ctx.dev_name) && strlen(main_ctx.dev_name2)) {
        display_exit();
    }
#endif
#if ISPDEMO_ENABLE_DRM
    deInitDrmDsp();
#endif
    return 0;

__FAILED:
    printf("test running exit");
    RK_MPI_SYS_Exit();
    return 0;
}
