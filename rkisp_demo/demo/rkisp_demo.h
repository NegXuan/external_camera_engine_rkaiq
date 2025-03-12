/*
 *  Copyright (c) 2019 Rockchip Corporation
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 */


#ifndef _RKISP_DEMO_H_
#define _RKISP_DEMO_H_

#include <linux/videodev2.h>
#include "uAPI2/rk_aiq_user_api2_imgproc.h"
#include "uAPI2/rk_aiq_user_api2_camgroup.h"
#include "common/list.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DBG(...) do { if(!silent) printf(__VA_ARGS__); } while(0)
#define ERR(...) do { printf(__VA_ARGS__); } while (0)

#define RAWBUF_MAX_FRAME 2

#define CONFIG_MPI
#ifdef CONFIG_MPI

#define TEST_VENC_MAX 2

#include <sys/poll.h>
#include <time.h>
//#include <libmpi/cstring>
//#include <libmpi/cstdlib>
#include <pthread.h>
#include <semaphore.h>
#include <libmpi/rk_defines.h>
#include <libmpi/rk_debug.h>
#include <libmpi/rk_mpi_gdc.h>
#include <libmpi/rk_mpi_vi.h>
#include <libmpi/rk_mpi_mb.h>
#include <libmpi/rk_mpi_sys.h>
#include <libmpi/rk_mpi_venc.h>
#include <libmpi/rk_mpi_vpss.h>
#include <libmpi/rk_mpi_vo.h>
#include <libmpi/rk_mpi_rgn.h>
#include <libmpi/rk_common.h>
#include <libmpi/rk_comm_rgn.h>
#include <libmpi/rk_comm_vi.h>
#include <libmpi/rk_comm_vo.h>
#include <libmpi/test_common.h>
#include <libmpi/test_comm_utils.h>
#include <libmpi/test_comm_argparse.h>
#include <libmpi/test_comm_app_vdec.h>
#include <libmpi/rk_mpi_cal.h>
#include <libmpi/rk_mpi_mmz.h>
#include <libmpi/rk_mpi_ivs.h>


//For RKNN
#include "rknn_api.h"

typedef enum rkTestVIMODE_E {
    TEST_VI_MODE_VI_ONLY = 0,
    TEST_VI_MODE_BIND_VENC = 1,
    TEST_VI_MODE_BIND_VENC_MULTI = 2,
    TEST_VI_MODE_BIND_VPSS_BIND_VENC = 3,
    TEST_VI_MODE_BIND_VO = 4,
    TEST_VI_MODE_MULTI_VI = 5,
    TEST_VI_MODE_VI_STREAM_ONLY = 6,
    TEST_VI_MODE_BIND_VDEC_BIND_VO = 7,
    TEST_VI_MODE_BIND_IVS = 8,
    TEST_VI_MODE_MULTI_CHN = 13,
    TEST_VI_EPTZ_VI_ONLY = 14,
    TEST_VI_FUNC_MODE = 15,
    TEST_VI_BIND_VENC_WRAP_SWITCH = 16,
} TEST_VI_MODE_E;

typedef struct _rkTestVencCfg {
    RK_BOOL bOutDebugCfg;
    VENC_CHN_ATTR_S stAttr;
    RK_CHAR dstFilePath[128];
    RK_CHAR dstFileName[128];
    RK_S32 s32ChnId;
    FILE *fp;
    RK_S32 selectFd;
} TEST_VENC_CFG;

typedef struct _rkMpiVICtx {
    RK_S32 width;
    RK_S32 height;
    RK_S32 u32SrcVirWidth;
    RK_S32 u32SrcVirHeight;
    RK_S32 devId;
    RK_S32 pipeId;
    RK_S32 channelId;
    RK_S32 vencChId;
    RK_S32 loopCountSet;
    MB_POOL stPool;
    COMPRESS_MODE_E enCompressMode;
    VI_CHN_ATTR_S stChnAttr;
    VI_SAVE_FILE_INFO_S stDebugFile;
    VIDEO_FRAME_INFO_S stViFrame;
    RK_CHAR *pSavePath;
    RK_BOOL bRefBufShare;
    RK_U32 u32DeBreath;
    RK_U32 u32BitRateKb;
    RK_U32 u32BitRateKbMin;
    RK_U32 u32BitRateKbMax;
    RK_U32 u32GopSize;
    RK_U32 maxWidth;
    RK_U32 maxHeight;
    RK_U32 u32DstCodec;
    RK_BOOL bSvc;
    TEST_VI_MODE_E enMode;
    VI_CHN_BUF_WRAP_S stChnWrap;
	RK_U32 u32SrcSize;
    // for venc
    TEST_VENC_CFG stVencCfg[TEST_VENC_MAX];
    VENC_STREAM_S stFrame[TEST_VENC_MAX];
	//crop position
	RK_S32 crop_x;
	RK_S32 crop_y;
} TEST_VENC_CTX_S;

#endif

typedef struct fakecam_rawbuffer_s {
    void        *vaddr;
    uint32_t    index;

    struct list_head list;
} fakecam_rawbuffer;

typedef struct _demo_context {
    char                    out_file[255];
    char                    dev_name[255];
    char                    dev_name2[255];
    char                    dev_name3[255];
    char                    dev_name4[255];
    char                    dev_name5[255];
    char                    sns_name[32];
    int                     dev_using;
    int                     width;
    int                     height;
    int                     format;
    int                     fd;
    struct v4l2_buffer		buf1;
    struct v4l2_buffer		buf2;
    enum v4l2_buf_type      buf_type;
    struct buffer           *buffers;
    unsigned int            n_buffers;
    int                     frame_count;
    FILE                    *fp;
    rk_aiq_sys_ctx_t*       aiq_ctx;
    rk_aiq_camgroup_ctx_t*  camgroup_ctx;
    int                     vop;
    int                     rkaiq;
    int                     writeFile;
    int                     writeFileSync;
    int                     pponeframe;
    int                     hdrmode;
    int                     limit_range;
    int                     fd_pp_input;
    int                     fd_isp_mp;
    struct buffer           *buffers_mp;
    int                     outputCnt;
    int                     skipCnt;
    bool                    use_poll;

    char                    yuv_dir_path[64];
    bool                    _is_yuv_dir_exist;
    int                     capture_yuv_num;
    bool                    is_capture_yuv;
    int                     ctl_type;
    char                    iqpath[256];
    char                    orppath[256];
    int                     orpRawW;
    int                     orpRawH;
    char                    orpRawFmt[10];
    rk_aiq_rawbuf_type_t    orpRawBufType;
    bool                    isOrp;
    bool                    orpStop;
    bool                    orpStopped;
    bool                    camGroup;

    fakecam_rawbuffer       rawBufs[RAWBUF_MAX_FRAME];
    pthread_mutex_t         mutex;
    struct list_head        queue;

    bool                    aovEnterSleep;
    bool                    aovPauseAiq;
    bool                    isAovMode;
    int                     aovLoopCnt;
    int                     aovContinueCnt;
    int                     aovLoopRunCnt;
    int                     aovContinueRunCnt;
#ifdef CONFIG_MPI
	TEST_VENC_CTX_S			venc_ctx;
    pthread_mutex_t         data_mutex;
#endif
    int                     fec_num;

//For RKNN parameters
	rknn_context			rknn_ctx;
	rknn_input_output_num	io_num;
	int						channel;
	int						rknn_width;
	int						rknn_height;
	rknn_input				inputs[1];
	rknn_tensor_attr		*output_attrs;
	float					scale_w;
	float					scale_h;
} demo_context_t;

#ifndef CAM_STATIC_FPS_CALCULATION
#define XCAM_STATIC_FPS_CALCULATION(objname, count)                                    \
    do {                                                                               \
        static uint32_t num_frame = 0;                                                 \
        static struct timeval last_sys_time;                                           \
        static struct timeval first_sys_time;                                          \
        static bool b_last_sys_time_init = false;                                      \
        if (!b_last_sys_time_init) {                                                   \
            gettimeofday(&last_sys_time, NULL);                                        \
            gettimeofday(&first_sys_time, NULL);                                       \
            b_last_sys_time_init = true;                                               \
        } else {                                                                       \
            if ((num_frame % count) == 0) {                                            \
                double total, current;                                                 \
                struct timeval cur_sys_time;                                           \
                gettimeofday(&cur_sys_time, NULL);                                     \
                total = (cur_sys_time.tv_sec - first_sys_time.tv_sec) * 1.0f +         \
                        (cur_sys_time.tv_usec - first_sys_time.tv_usec) / 1000000.0f;  \
                current = (cur_sys_time.tv_sec - last_sys_time.tv_sec) * 1.0f +        \
                          (cur_sys_time.tv_usec - last_sys_time.tv_usec) / 1000000.0f; \
                DBG("%s Current fps: %.2f, Total avg fps: %.2f\n", #objname,           \
                    ((float)(count)) / current, (float)num_frame / total);             \
                last_sys_time = cur_sys_time;                                          \
            }                                                                          \
        }                                                                              \
        ++num_frame;                                                                   \
    } while (0)
#endif

#ifdef __cplusplus
};
#endif

#endif
