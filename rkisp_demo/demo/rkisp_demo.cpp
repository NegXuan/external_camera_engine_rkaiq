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
#include "awb_algo_demo/third_party_awb_algo.h"  //for rk3588
//#include "awb_algo_demo/third_party_awbV32_algo.h" //for rv1106
//#include "awb_algo_demo/third_party_awbV39_algo.h" //for rk3576

#include "af_algo_demo/third_party_af_algo.h"
#if USE_NEWSTRUCT
#include "uAPI2/rk_aiq_user_api2_stats.h"
#endif
#if ISPDEMO_ENABLE_RGA && ISPDEMO_ENABLE_DRM
#include "display.h"
#include "rga.h"
#endif

//For RKNN
#include "RgaUtils.h"
#include "im2d.h"
#include "postprocess.h"
#include "rknn_api.h"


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
#include "rk_ispfec_api.h"
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <libdrm/drm_mode.h>
#include <drm_fourcc.h>
#include <opencv2/opencv.hpp>

static unsigned char* model_data;
static bool npu_IsNoReady = false;
static cv::Mat img;

#define FEC_MAX		2	//FEC max number, up to 2 for RK3588

struct drm_buf {
    int fb_id;
    uint32_t handle;
    uint32_t size;
    uint32_t pitch;
    char *map;
    int dmabuf_fd;
};

bool fec1_isFinish = false;
bool fec1_isReady = true;
static rk_ispfec_ctx_t *g_ispfec_ctx1 = NULL;
static rk_ispfec_cfg_t g_ispfec_cfg;
struct drm_buf g_drm_buf_pic_out;
struct drm_buf g_drm_buf_xint;
struct drm_buf g_drm_buf_xfra;
struct drm_buf g_drm_buf_yint;
struct drm_buf g_drm_buf_yfra;

#if (FEC_MAX == 2)
bool fec2_isFinish = false;
bool fec2_isReady = true;
static rk_ispfec_ctx_t *g_ispfec_ctx2 = NULL;
static rk_ispfec_cfg_t g_ispfec2_cfg;
struct drm_buf g_drm_buf_pic_out2;
struct drm_buf g_drm_buf_xint2;
struct drm_buf g_drm_buf_xfra2;
struct drm_buf g_drm_buf_yint2;
struct drm_buf g_drm_buf_yfra2;
#endif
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

#if(FEC_MAX==2)
int init_ispfec2_bufs(rk_ispfec_cfg_t* cfg)
{
    int ret = 0;
    int drm_fd = drmOpen("rockchip", NULL);
    if (drm_fd < 0) {
        printf("failed to open rockchip drm\n");
        return -1;
    }

    int mesh_size = rk_ispfec_api_calFecMeshsize(cfg->in_width, cfg->in_height);

    ret = alloc_drm_buffer(drm_fd, mesh_size * 2, 1, 8, &g_drm_buf_xint2);
    if (ret)
        goto close_drm_fd2;
    printf("xint2 fd:%d size:%d\n", g_drm_buf_xint2.dmabuf_fd, g_drm_buf_xint2.size);

    ret = alloc_drm_buffer(drm_fd, mesh_size, 1, 8, &g_drm_buf_xfra2);
    if (ret)
        goto free_drm_buf_xint2;
    printf("xfra fd:%d size:%d\n", g_drm_buf_xfra2.dmabuf_fd, g_drm_buf_xfra2.size);

    ret = alloc_drm_buffer(drm_fd, mesh_size * 2, 1, 8, &g_drm_buf_yint2);
    if (ret)
        goto free_drm_buf_xfra2;
    printf("yint fd:%d size:%d\n", g_drm_buf_yint2.dmabuf_fd, g_drm_buf_yint2.size);

    ret = alloc_drm_buffer(drm_fd, mesh_size, 1, 8, &g_drm_buf_yfra2);
    if (ret)
        goto free_drm_buf_yint2;
    printf("yfra fd:%d size:%d\n", g_drm_buf_yfra2.dmabuf_fd, g_drm_buf_yfra2.size);

    ret = alloc_drm_buffer(drm_fd, cfg->out_width, cfg->out_height * 3 / 2, 8, &g_drm_buf_pic_out2);
    if (ret)
        goto free_drm_buf_yfra2;
    printf("out pic fd:%d size:%d\n", g_drm_buf_pic_out2.dmabuf_fd, g_drm_buf_pic_out2.size);

    cfg->mesh_xint.dmaFd = g_drm_buf_xint2.dmabuf_fd;
    cfg->mesh_xint.size = g_drm_buf_xint2.size;
    cfg->mesh_xint.vir_addr = g_drm_buf_xint2.map;

    cfg->mesh_xfra.dmaFd = g_drm_buf_xfra2.dmabuf_fd;
    cfg->mesh_xfra.size = g_drm_buf_xfra2.size;
    cfg->mesh_xfra.vir_addr = g_drm_buf_xfra2.map;

    cfg->mesh_yint.dmaFd = g_drm_buf_yint2.dmabuf_fd;
    cfg->mesh_yint.size = g_drm_buf_yint2.size;
    cfg->mesh_yint.vir_addr = g_drm_buf_yint2.map;

    cfg->mesh_yfra.dmaFd = g_drm_buf_yfra2.dmabuf_fd;
    cfg->mesh_yfra.size = g_drm_buf_yfra2.size;
    cfg->mesh_yfra.vir_addr = g_drm_buf_yfra2.map;

    goto close_drm_fd2;

free_drm_buf_pic_out:
    free_drm_buffer(drm_fd, &g_drm_buf_pic_out2);
free_drm_buf_yfra2:
    free_drm_buffer(drm_fd, &g_drm_buf_yfra2);
free_drm_buf_yint2:
    free_drm_buffer(drm_fd, &g_drm_buf_yfra2);
free_drm_buf_xfra2:
    free_drm_buffer(drm_fd, &g_drm_buf_xfra2);
free_drm_buf_xint2:
    free_drm_buffer(drm_fd, &g_drm_buf_xint2);
close_drm_fd2:
    close(drm_fd);

    return ret;
}
#endif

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
#if(FEC_MAX == 2)
	free_drm_buffer(-1, &g_drm_buf_pic_out2);
    free_drm_buffer(-1, &g_drm_buf_yfra2);
    free_drm_buffer(-1, &g_drm_buf_yfra2);
    free_drm_buffer(-1, &g_drm_buf_xfra2);
    free_drm_buffer(-1, &g_drm_buf_xint2);
#endif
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

static void errno_exit(demo_context_t *ctx, const char *s)
{
    ERR("%s: %s error %d, %s\n", get_sensor_name(ctx), s, errno, strerror(errno));
    //exit(EXIT_FAILURE);
}

static void dump_tensor_attr(rknn_tensor_attr* attr)
{
  printf("  index=%d, name=%s, n_dims=%d, dims=[%d, %d, %d, %d], n_elems=%d, size=%d, fmt=%s, type=%s, qnt_type=%s, "
         "zp=%d, scale=%f\n",
         attr->index, attr->name, attr->n_dims, attr->dims[0], attr->dims[1], attr->dims[2], attr->dims[3],
         attr->n_elems, attr->size, get_format_string(attr->fmt), get_type_string(attr->type),
         get_qnt_type_string(attr->qnt_type), attr->zp, attr->scale);
}

double __get_us(struct timeval t) { return (t.tv_sec * 1000000 + t.tv_usec); }

static unsigned char* load_data(FILE* fp, size_t ofst, size_t sz)
{
	unsigned char* data;
	int            ret;

	data = NULL;

	if (NULL == fp) {
		return NULL;
	}

	ret = fseek(fp, ofst, SEEK_SET);
	if (ret != 0) {
		printf("blob seek failure.\n");
		return NULL;
	}

	data = (unsigned char*)malloc(sz);
	if (data == NULL) {
		printf("buffer malloc failure.\n");
		return NULL;
	}
	ret = fread(data, 1, sz, fp);
	return data;
}


static unsigned char* load_model(const char* filename, int* model_size)
{
	FILE*          fp;
	unsigned char* data;

	fp = fopen(filename, "rb");
	if (NULL == fp) {
		printf("Open file %s failed.\n", filename);
		return NULL;
	}

	fseek(fp, 0, SEEK_END);
	int size = ftell(fp);

	data = load_data(fp, 0, size);

	fclose(fp);

	*model_size = size;
	return data;
}

/*init npu model*/
int NPU_rknnInit(demo_context_t *main_ctx)
{
	printf("loading mode...\n");
	int model_data_size = 0;
	const char *model_name = "retinaface.rknn";
	//const char *model_name = "yolov8n.rknn";
	model_data = load_model(model_name, &model_data_size);

	/*-----npu process ------*/
	int ret = rknn_init(&main_ctx->rknn_ctx, model_data, model_data_size, 0, NULL);
	if (ret < 0) {
		printf("rknn_init error ret=%d\n", ret);
		return 1;
	}

	rknn_sdk_version version;
	ret = rknn_query(main_ctx->rknn_ctx, RKNN_QUERY_SDK_VERSION, &version, sizeof(rknn_sdk_version));
	if (ret < 0) {
		printf("rknn_init error ret=%d\n", ret);
		return 1;
	}
	printf("sdk version: %s driver version: %s\n", version.api_version, version.drv_version);

	ret = rknn_query(main_ctx->rknn_ctx, RKNN_QUERY_IN_OUT_NUM, &main_ctx->io_num, sizeof(main_ctx->io_num));
	if (ret < 0) {
		printf("rknn_init error ret=%d\n", ret);
		return 1;
	}
	printf("model input num: %d, output num: %d\n", main_ctx->io_num.n_input, main_ctx->io_num.n_output);

	rknn_tensor_attr input_attrs[main_ctx->io_num.n_input];
	memset(input_attrs, 0, sizeof(input_attrs));
	for (int i = 0; i < main_ctx->io_num.n_input; i++) {
		input_attrs[i].index = i;
		ret = rknn_query(main_ctx->rknn_ctx, RKNN_QUERY_INPUT_ATTR, &(input_attrs[i]), sizeof(rknn_tensor_attr));
		if (ret < 0) {
			printf("rknn_query RKNN_QUERY_INPUT_ATTR error ret=%d\n", ret);
		}
		dump_tensor_attr(&(input_attrs[i]));
	}

	main_ctx->output_attrs = (rknn_tensor_attr*)malloc(main_ctx->io_num.n_output * sizeof(rknn_tensor_attr));
	memset(main_ctx->output_attrs, 0, sizeof(main_ctx->output_attrs));
	for (int i = 0; i < main_ctx->io_num.n_output; i++) {
		main_ctx->output_attrs[i].index = i;
		ret = rknn_query(main_ctx->rknn_ctx, RKNN_QUERY_OUTPUT_ATTR, &(main_ctx->output_attrs[i]), sizeof(rknn_tensor_attr));
		dump_tensor_attr(&(main_ctx->output_attrs[i]));
	}

	if (input_attrs[0].fmt == RKNN_TENSOR_NCHW) {
		printf("model is NCHW input fmt\n");
		main_ctx->channel = input_attrs[0].dims[1];
		main_ctx->rknn_width   = input_attrs[0].dims[2];
		main_ctx->rknn_height  = input_attrs[0].dims[3];
	} else {
		printf("model is NHWC input fmt\n");
		main_ctx->rknn_width   = input_attrs[0].dims[1];
		main_ctx->rknn_height  = input_attrs[0].dims[2];
		main_ctx->channel = input_attrs[0].dims[3];
	}

	printf("model input height=%d, width=%d, channel=%d\n", main_ctx->rknn_height, main_ctx->rknn_width, main_ctx->channel);

	memset(main_ctx->inputs, 0, sizeof(main_ctx->inputs));
	main_ctx->inputs[0].index        = 0;
	main_ctx->inputs[0].type         = RKNN_TENSOR_UINT8;
	main_ctx->inputs[0].size         = main_ctx->rknn_width * main_ctx->rknn_height * main_ctx->channel;
	main_ctx->inputs[0].fmt          = RKNN_TENSOR_NHWC;
	main_ctx->inputs[0].pass_through = 0;

	printf("NPU init finish...\n");
	return 0;
}


static void *  NPU_SetCropPosition(void *arg)
{
	printf("=====NPU_process start=====\n");
	struct timeval start_time, stop_time;
	demo_context_t *main_ctx = (demo_context_t *)arg;
	char text[256];
	while(1)
	{
		while(npu_IsNoReady == false)	//wait for FEC1 process thread set npu_IsNoReady to true, mean npu start working
		{
			usleep(1);
			if(fec1_isFinish)
				goto finish;
		}
		TEST_VENC_CTX_S *venc_ctx = &main_ctx->venc_ctx;
		int border = 0;
		int ret = 0, i = 0;
		std::vector<float>    out_scales;
		std::vector<int32_t>  out_zps;
		const float    nms_threshold      = NMS_THRESH;
		//const float    box_conf_threshold = BOX_THRESH;
		const float    box_conf_threshold = 0.3;
		detect_result_group_t detect_result_group;
		static int x1 = 0, x2 = 0, y1 = 0, y2 = 0;
		static int point_1_x = 0, point_2_x = 0, point_3_x = 0, point_4_x = 0, point_5_x = 0;
		static int point_1_y = 0, point_2_y = 0, point_3_y = 0, point_4_y = 0, point_5_y = 0;

		rknn_output outputs[main_ctx->io_num.n_output];
		memset(outputs, 0, sizeof(outputs));
		for (int i = 0; i < main_ctx->io_num.n_output; i++) {
			if (i != 1)
				outputs[i].want_float = 0;
			else
				outputs[i].want_float = 1;
		}

		int img_width  = img.cols;
		int img_height = img.rows;

		main_ctx->scale_w = (float)main_ctx->rknn_width / img_width;
		main_ctx->scale_h = main_ctx->scale_w;

		cv::Mat resize_img;
		cv::resize(img, resize_img, cv::Size(640, 360));
		cv::copyMakeBorder(resize_img, resize_img, 0, 280, 0, 0, cv::BorderTypes::BORDER_CONSTANT, cv::Scalar(0, 0, 0));
		main_ctx->inputs[0].buf = resize_img.data;

		ret = rknn_inputs_set(main_ctx->rknn_ctx, main_ctx->io_num.n_input, main_ctx->inputs);	 //?
		gettimeofday(&stop_time, NULL);

		ret = rknn_run(main_ctx->rknn_ctx, NULL);
		gettimeofday(&stop_time, NULL);

		ret = rknn_outputs_get(main_ctx->rknn_ctx, main_ctx->io_num.n_output, outputs, NULL);

		for (i = 0; i < main_ctx->io_num.n_output; ++i) {
			out_scales.push_back(main_ctx->output_attrs[i].scale);
			out_zps.push_back(main_ctx->output_attrs[i].zp);
		}
		post_process((int8_t*)outputs[0].buf, (float*)outputs[1].buf, (int8_t*)outputs[2].buf, main_ctx->rknn_height, main_ctx->rknn_width,
					box_conf_threshold, nms_threshold, main_ctx->scale_w, main_ctx->scale_h, out_zps, out_scales, &detect_result_group);

		for (i = 0; i < detect_result_group.count; i++) {
			detect_result_t* det_result = &(detect_result_group.results[i]);
			sprintf(text, "%s %.1f%%", det_result->name, det_result->prop * 100);
			printf("%s @ (%d %d %d %d) %f\n", det_result->name, det_result->box.left, det_result->box.top,
					det_result->box.right, det_result->box.bottom, det_result->prop);
			x1 = det_result->box.left;
			y1 = det_result->box.top;
			x2 = det_result->box.right;
			y2 = det_result->box.bottom;

			point_1_x = det_result->point.point_1_x;
			point_1_y = det_result->point.point_1_y;
			point_2_x = det_result->point.point_2_x;
			point_2_y = det_result->point.point_2_y;
			point_3_x = det_result->point.point_3_x;
			point_3_y = det_result->point.point_3_y;
			point_4_x = det_result->point.point_4_x;
			point_4_y = det_result->point.point_4_y;
			point_5_x = det_result->point.point_5_x;
			point_5_y = det_result->point.point_5_y;

			rectangle(img, cv::Point(x1, y1), cv::Point(x2, y2), cv::Scalar(255, 0, 0, 255), 3);
			putText(img, text, cv::Point(x1, y1 + 12), cv::FONT_HERSHEY_SIMPLEX, 0.5, cv::Scalar(0, 0, 0));
			circle(img, cv::Point(point_1_x, point_1_y), 2, cv::Scalar(255, 0, 0), -1);
			circle(img, cv::Point(point_2_x, point_2_y), 2, cv::Scalar(0, 255, 0), -1);
			circle(img, cv::Point(point_3_x, point_3_y), 2, cv::Scalar(0, 0, 255), -1);
			circle(img, cv::Point(point_4_x, point_4_y), 2, cv::Scalar(0, 255, 255), -1);
			circle(img, cv::Point(point_5_x, point_5_y), 2, cv::Scalar(255, 0, 255), -1);
		}
		main_ctx->venc_ctx.crop_x = point_3_x - 960;
		main_ctx->venc_ctx.crop_y = point_3_y;

		ret = rknn_outputs_release(main_ctx->rknn_ctx, main_ctx->io_num.n_output, outputs);

		npu_IsNoReady = false;
		gettimeofday(&stop_time, NULL);
	}

finish:
	printf("=====npu set crop position end=====\n");
	npu_IsNoReady = false;
	return 0;
}

static int xioctl(int fh, int request, void *arg)
{
    int r;
    do {
        r = ioctl(fh, request, arg);
    } while (-1 == r && EINTR == errno);
    return r;
}

#if (FEC_MAX == 2)
static void * Fec2ProcessFrame(void *arg)
{
	printf("=====fec2_process start=====\n");
	demo_context_t *ctx = (demo_context_t *)arg;
	RK_U32 s32Ret = 0;
	while(1)
	{
		//printf("=====fec2_process waite for start=====\n");
		while(fec2_isReady)	//wait for main thread set isReady to false
		{
			usleep(1);
			if(fec2_isFinish)
				goto finish;
		}
		int i = ctx->buf2.index, dstFd = g_drm_buf_pic_out2.dmabuf_fd;
		rk_ispfec_api_process(g_ispfec_ctx2, ctx->buffers[i].export_fd, dstFd);
		void* p = g_drm_buf_pic_out2.map;
#ifdef CONFIG_MPI
		pthread_mutex_lock(&ctx->data_mutex);
		ctx->venc_ctx.stViFrame.stVFrame.pMbBlk = RK_MPI_MB_GetMB(ctx->venc_ctx.stPool, ctx->venc_ctx.u32SrcSize, RK_TRUE);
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
		RK_MPI_MB_ReleaseMB(ctx->venc_ctx.stViFrame.stVFrame.pMbBlk);
        if (s32Ret != RK_SUCCESS)
            RK_LOGE("fec2 RK_MPI_MP_ReleaseMB fail %x", s32Ret);
        else
			RK_LOGD("fec2 RK_MPI_MP_ReleaseMB OK");
		pthread_mutex_unlock(&ctx->data_mutex);
#endif
		fec2_isReady = true;
	}

finish:
	printf("=====fec2_process end2=====\n");
	fec2_isReady = true;
	return 0;
}
#endif

static void * Fec1ProcessFrame(void *arg)
{
	demo_context_t *ctx = (demo_context_t *)arg;
	printf("=====fec1_process start=====\n");
	RK_U32 s32Ret = 0;
	while(1)
	{
		//printf("=====fec1_process waite for start=====\n");
		while(fec1_isReady)	//wait for main thread set isReady to false
		{
			usleep(1);
			if(fec1_isFinish)
				goto finish;
		}
		int i = ctx->buf1.index, dstFd = g_drm_buf_pic_out.dmabuf_fd;
		rk_ispfec_api_process(g_ispfec_ctx1, ctx->buffers[i].export_fd, dstFd);
		void* p = g_drm_buf_pic_out.map;

#ifdef CONFIG_MPI
		pthread_mutex_lock(&ctx->data_mutex);
		ctx->venc_ctx.stViFrame.stVFrame.pMbBlk = RK_MPI_MB_GetMB(ctx->venc_ctx.stPool, ctx->venc_ctx.u32SrcSize, RK_TRUE);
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
		RK_MPI_MB_ReleaseMB(ctx->venc_ctx.stViFrame.stVFrame.pMbBlk);
        if (s32Ret != RK_SUCCESS)
            RK_LOGE("fec1 RK_MPI_MP_ReleaseMB fail %x", s32Ret);
        else
			RK_LOGD("fec1 RK_MPI_MP_ReleaseMB OK");
		pthread_mutex_unlock(&ctx->data_mutex);
#endif
		fec1_isReady = true;
	}

finish:
	printf("=====fec1_process end2=====\n");
	fec1_isReady = true;
	return 0;
}

static int read_frame(demo_context_t *ctx)
{
    struct v4l2_buffer buf;
    int i, bytesused;
    int buf_fd = -1;
    void* buf_addr = NULL;
	void *npu_buf;

    CLEAR(buf);

    buf.type = ctx->buf_type;
    buf.memory = V4L2_MEMORY_MMAP;

    struct v4l2_plane planes[FMT_NUM_PLANES];
    memset(planes, 0, sizeof(struct v4l2_plane)*FMT_NUM_PLANES);
    if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == ctx->buf_type) {
        buf.m.planes = planes;
        buf.length = FMT_NUM_PLANES;
    }

//fec_num=1, use FEC1, =2 user FEC2
	if(ctx->fec_num == 1)	//use FEC1
	{
		while (!fec1_isReady)	//wait for fec1 process finish and set isReady ture
		{
			usleep(1);
		}
	}
#if(FEC_MAX == 2)
	else	//use FEC2
	{
		while (!fec2_isReady)	//wait for fec2 process finish and set isReady ture
		{
			usleep(1);
		}
	}
#endif
    if (-1 == xioctl(ctx->fd, VIDIOC_DQBUF, &buf))	//get stream data from buffer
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
	if(ctx->fec_num == 1)
	{
		ctx->buf1 = buf;
		fec1_isReady = false;	//set false, fec1 process start
	}
#if(FEC_MAX == 2)
	else
	{
		ctx->buf2 = buf;
		fec2_isReady = false;	//set false, fec2 process start
	}
#endif
#endif
#endif
    if (ctx->vop) {
        int dispWidth, dispHeight;

        dispWidth = 1920;
        dispHeight = 1080;

        drmDspFrame(ctx->width, ctx->height, dispWidth, dispHeight, buf_fd, buf_addr, DRM_FORMAT_NV12);
    }

	while(npu_IsNoReady)
		usleep(1);
	/*-----img format change-----*/
	npu_buf = g_drm_buf_pic_out.map;
	cv::Mat yuyv_mat(ctx->venc_ctx.height * 3 / 2, ctx->venc_ctx.width, CV_8UC1, npu_buf);

	if (yuyv_mat.empty()) {
		std::cerr << "Failed to get raw image!"<< std::endl;
	    return 0;
	}
	// 转换为BGR
	cv::Mat bgr_mat;
	cv::cvtColor(yuyv_mat, bgr_mat, cv::COLOR_YUV2BGR_NV12);

	if (bgr_mat.empty()) {
		std::cerr << "Failed to get bgr image!"<< std::endl;
	    return 0;
	}

	if (bgr_mat.cols <= 0 || bgr_mat.rows <= 0) {
		std::cerr << "Invalid image size!" << std::endl;
	    return 0;
	}
	cv::copyMakeBorder(bgr_mat, img, 0, 1680, 0, 0, cv::BorderTypes::BORDER_CONSTANT, cv::Scalar(0, 0, 0));
	npu_IsNoReady = true;	//star npu

    if (-1 == xioctl(ctx->fd, VIDIOC_QBUF, &buf))	//release buffer
        errno_exit(ctx, "VIDIOC_QBUF");

    return 0;
}

#ifdef CONFIG_MPI
static RK_U32 unit_test_get_size(TEST_VENC_CTX_S *venc_ctx);
#endif

static void mainloop(demo_context_t *ctx)
{
	pthread_t fec1_process_thread, fec2_process_thread, NPU_process_thread;
    pthread_create(&fec1_process_thread, NULL, Fec1ProcessFrame, (void *)ctx);
#if (FEC_MAX == 2)
    pthread_create(&fec2_process_thread, NULL, Fec2ProcessFrame, (void *)ctx);
#endif
	pthread_create(&NPU_process_thread, NULL, NPU_SetCropPosition, (void *)ctx);

#ifdef CONFIG_MPI
	RK_S32 s32Ret;
    MB_POOL_CONFIG_S stMbPoolCfg;
    memset(&stMbPoolCfg, 0, sizeof(MB_POOL_CONFIG_S));

    ctx->venc_ctx.u32SrcSize = unit_test_get_size(&ctx->venc_ctx);

	stMbPoolCfg.u64MBSize = ctx->venc_ctx.u32SrcSize;
    stMbPoolCfg.u32MBCnt = 4;
    stMbPoolCfg.enAllocType = MB_ALLOC_TYPE_DMA;
    ctx->venc_ctx.stPool = RK_MPI_MB_CreatePool(&stMbPoolCfg);
	if (ctx->venc_ctx.stPool == MB_INVALID_POOLID)
	{
		printf("===== venc_ctx stPool create failed!!=====\n");
	}
#endif

    while ((ctx->frame_count == -1) || (ctx->frame_count-- > 0)) {
		if (ctx->frame_count%FEC_MAX)	//=1, use FEC2
			ctx->fec_num = 2;
		else
			ctx->fec_num = 1;		//=0, use FEC1
		//printf("=====Frame number is :%d =====\n", ctx->frame_count+1);
		read_frame(ctx);
        XCAM_STATIC_FPS_CALCULATION(rkisp_demo, 60);
    }

	while(!fec1_isReady)	//fec1 finish job, status is ready
	{
		usleep(1*1000);	//wait 5ms check fec ready or not
		if(fec1_isReady)
			fec1_isFinish = true;
	}

#if (FEC_MAX == 2)
	while(!fec2_isReady)	//fec2 finish job, status is ready
	{
		usleep(1*1000);	//wait 5ms check fec ready or not
		if(fec2_isReady)
			fec2_isFinish = true;
	}
#endif

}

static void stop_capturing(demo_context_t *ctx)
{
    enum v4l2_buf_type type;

    type = ctx->buf_type;
    if (-1 == xioctl(ctx->fd, VIDIOC_STREAMOFF, &type))
        errno_exit(ctx, "VIDIOC_STREAMOFF");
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
	RK_U32 s32Ret = 0;
	if (ctx->venc_ctx.stPool)
		RK_MPI_MB_DestroyPool(ctx->venc_ctx.stPool);
	RK_MPI_SYS_Exit();
#endif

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
	rk_ispfec_api_deinit(g_ispfec_ctx1);
    g_ispfec_ctx1 = NULL;
#if (FEC_MAX == 2)
	rk_ispfec_api_deinit(g_ispfec_ctx2);
    g_ispfec_ctx2 = NULL;
#endif
#endif

    uninit_device(ctx);
    close_device(ctx);

    while (!list_empty(&ctx->queue)) {
        fakecam_rawbuffer* buf = list_first_entry(&ctx->queue, fakecam_rawbuffer, list);
        list_del(&buf->list);
    }

    if (ctx->fp)
        fclose(ctx->fp);

	if (ctx->output_attrs)
		free(ctx->output_attrs);

	if (ctx->rknn_ctx)
	{
		deinitPostProcess();
		rknn_destroy(ctx->rknn_ctx);
	}

	if (model_data) {
		free(model_data);
	}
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
                if (ctx->ctl_type == TEST_CTL_TYPE_DEFAULT) {
                    start_capturing(ctx);
                }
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
        start_capturing(ctx);
    }
}

#ifdef CONFIG_MPI
#define FORCE_DISTANCE 500	//移动距离达到时，强制切换裁剪区域
#define MOVE_STEP 5		//镜头移动步长
#define KEEP_STEP 5		//镜头保持不变的范围

void VencCropFrame(TEST_VENC_CTX_S * venc_ctx)
{
	//TEST_VI_CTX_S *ctx = reinterpret_cast<TEST_VI_CTX_S *>(vctx);
	VENC_CHN_PARAM_S        stParam;

	memset(&stParam, 0, sizeof(VENC_CHN_PARAM_S));

	static unsigned int old_x = 0;
	static unsigned int old_y = 0;
	int dstx = 0, dsty = 0;

	RK_MPI_VENC_GetChnParam(venc_ctx->stVencCfg[1].s32ChnId, &stParam);

	//set x&y border
	if ( venc_ctx->crop_x < 0)
		venc_ctx->crop_x = 0;
	else if ( venc_ctx->crop_x >= venc_ctx->width / 2 )
		venc_ctx->crop_x = venc_ctx->width / 2 - 1;

	if ( venc_ctx->crop_y < 0)
		venc_ctx->crop_y = 0;
	else if ( venc_ctx->crop_y >= venc_ctx->height / 2 )
		venc_ctx->crop_y = venc_ctx->height / 2 - 1;

	dstx = venc_ctx->crop_x - old_x;
	dstx = abs(dstx);
	if( venc_ctx->crop_x > old_x && dstx > KEEP_STEP && dstx < FORCE_DISTANCE)
		venc_ctx->crop_x = old_x + MOVE_STEP;
	else if( venc_ctx->crop_x < old_x && dstx > KEEP_STEP && dstx < FORCE_DISTANCE)
		venc_ctx->crop_x = old_x - MOVE_STEP;
	else if( dstx <= KEEP_STEP )
		venc_ctx->crop_x = old_x;

	old_x = venc_ctx->crop_x;

	dsty = venc_ctx->crop_y - old_y;
	dsty = abs(dsty);
	if( venc_ctx->crop_y > old_y && dsty > KEEP_STEP && dsty < FORCE_DISTANCE)
		venc_ctx->crop_y = old_y + MOVE_STEP;
	else if( venc_ctx->crop_y < old_y && dsty > KEEP_STEP && dsty < FORCE_DISTANCE)
		venc_ctx->crop_y = old_y - MOVE_STEP;
	else if( dsty <= KEEP_STEP )
		venc_ctx->crop_y = old_y;

	old_y = venc_ctx->crop_y;

	printf("-----test: cropx=%d, cropy=%d-----\n", venc_ctx->crop_x, venc_ctx->crop_y);

	stParam.stCropCfg.enCropType = VENC_CROP_ONLY;
    stParam.stCropCfg.stCropRect.s32X = venc_ctx->crop_x;
    stParam.stCropCfg.stCropRect.s32Y = venc_ctx->crop_y;
	stParam.stCropCfg.stCropRect.u32Width = 1920;
    stParam.stCropCfg.stCropRect.u32Height = 1080;

	RK_MPI_VENC_SetChnParam(venc_ctx->stVencCfg[1].s32ChnId, &stParam);

}

static void * VencChnGetFrame(void *arg) {
    pthread_detach (pthread_self());
    RK_S32 i, s32Ret;
    int loopCnt = 0;
    RK_S32 waitTime = -1;
    void *pData = RK_NULL;
    TEST_VENC_CTX_S *venc_ctx = (TEST_VENC_CTX_S*)arg;
    RK_S32 u32DstCount = ((venc_ctx->enMode == TEST_VI_MODE_BIND_VENC_MULTI) ? 2 : 1);
	printf("=====vencGetFrame start =====\n");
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
	printf("=====get frame finish=====\n");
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

    stPicBufAttr.u32Width = venc_ctx->u32SrcVirWidth;
    stPicBufAttr.u32Height = venc_ctx->u32SrcVirHeight;
    stPicBufAttr.enPixelFormat = (PIXEL_FORMAT_E)venc_ctx->stChnAttr.enPixelFormat;
    stPicBufAttr.enCompMode = (COMPRESS_MODE_E)venc_ctx->enCompressMode;
    s32Ret = RK_MPI_CAL_COMM_GetPicBufferSize(&stPicBufAttr, &stMbPicCalResult);
    if (s32Ret != RK_SUCCESS) {
        return s32Ret;
    }

    return stMbPicCalResult.u32MBSize;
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
	venc_ctx->width = main_ctx->width;
	venc_ctx->height = main_ctx->height;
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
	venc_ctx->stChnAttr.u32Depth = 0;
	venc_ctx->stChnAttr.stIspOpt.u32BufCount = 3;
	venc_ctx->stChnAttr.stFrameRate.s32SrcFrameRate = 60;
	venc_ctx->stChnAttr.stFrameRate.s32DstFrameRate = 60;

	//Init Frame info.
	venc_ctx->stViFrame.stVFrame.pMbBlk = NULL;
    venc_ctx->stViFrame.stVFrame.u32Width = venc_ctx->width;
    venc_ctx->stViFrame.stVFrame.u32Height = venc_ctx->height;
    venc_ctx->stViFrame.stVFrame.u32VirWidth = venc_ctx->width;
    venc_ctx->stViFrame.stVFrame.u32VirHeight = venc_ctx->height;

	venc_ctx->crop_x = 0;
	venc_ctx->crop_y = 0;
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
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.u32PicWidth = 3840;//ctx->width;
    ctx->stVencCfg[u32Ch].stAttr.stVencAttr.u32PicHeight = 2160;//ctx->height;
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
    stParam.stFrameRate.s32SrcFrmRateNum = 20;
    stParam.stFrameRate.s32SrcFrmRateDen = 1;
    stParam.stFrameRate.s32DstFrmRateNum = 20;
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
            memcpy(&venc_ctx->stDebugFile.aFilePath, "/home/khadas", strlen("/home/khadas"));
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
		.buf1 = NULL,
#if (FEC_MAX == 2)
		.buf2 = NULL,
#endif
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
		.io_num = NULL,
		.channel = 3,
		.rknn_width = 0,
		.rknn_height = 0,
		.inputs = NULL,
    };

	pthread_mutex_init(&main_ctx.mutex, NULL);
    INIT_LIST_HEAD(&main_ctx.queue);
    for (int32_t i = 0; i < RAWBUF_MAX_FRAME; i++)
        main_ctx.rawBufs[i].vaddr = NULL;

    parse_args(argc, argv, &main_ctx);

	if (NPU_rknnInit(&main_ctx))
	{
		printf("NPU init failed\n");
		return -1;
	}

#ifdef CONFIG_MPI
	int s32Ret;
	init_venc_cts_s(&main_ctx);

	if (RK_MPI_SYS_Init() != RK_SUCCESS)
	{
        printf("rk mpi sys init fail!\n");
        goto __FAILED;
    }

	if (init_venc(&main_ctx.venc_ctx) != RK_SUCCESS)
	{
        printf("rk mpi venc init fail!\n");
		RK_MPI_MB_ReleaseMB(&main_ctx.venc_ctx.stViFrame.stVFrame.pMbBlk);
        goto __FAILED;
	}

	pthread_mutex_init(&main_ctx.data_mutex, NULL);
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
	g_ispfec_ctx1 = rk_ispfec_api_init(&g_ispfec_cfg);
#if (FEC_MAX == 2)
    g_ispfec2_cfg.in_width     = main_ctx.width;
    g_ispfec2_cfg.in_height    = main_ctx.height;
    g_ispfec2_cfg.out_width     = main_ctx.width;
    g_ispfec2_cfg.out_height    = main_ctx.height;
    g_ispfec2_cfg.in_fourcc = 0;
    g_ispfec2_cfg.out_fourcc = 0;

    g_ispfec2_cfg.mesh_upd_mode = RK_ISPFEC_UPDATE_MESH_ONLINE;
    g_ispfec2_cfg.u.mesh_online.light_center[0] = 1990.17680889431;
    g_ispfec2_cfg.u.mesh_online.light_center[1] = 1140.37391560139;
    g_ispfec2_cfg.u.mesh_online.coeff[0] = -2564.84884491608;
    g_ispfec2_cfg.u.mesh_online.coeff[1] = 0.000506146930962507;
    g_ispfec2_cfg.u.mesh_online.coeff[2] = -2.9506485660338e-007;
    g_ispfec2_cfg.u.mesh_online.coeff[3] = 9.256653307e-011;
    g_ispfec2_cfg.u.mesh_online.correct_level = 250;
    g_ispfec2_cfg.u.mesh_online.direction = RK_ISPFEC_CORRECT_DIRECTION_Y;
    g_ispfec2_cfg.u.mesh_online.style = RK_ISPFEC_KEEP_ASPECT_RATIO_REDUCE_FOV;

    init_ispfec2_bufs(&g_ispfec2_cfg);
	g_ispfec_ctx2 = rk_ispfec_api_init(&g_ispfec2_cfg);
#endif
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
#ifdef CONFIG_MPI
    RK_MPI_SYS_Exit();
#endif
    return 0;
}
