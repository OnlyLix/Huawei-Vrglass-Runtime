/*
 * Shared memory contract between posehost (the fake vrserver that loads the
 * vendor driver) and our Monado based runtime.
 *
 * Version 2 ("XHP7"): everything the vendor hands over in DriverPose_t is
 * carried through, plus the display geometry the vendor pushes to the host.
 * Both sides are compiled from this one header so the layout cannot drift.
 *
 * Pure C, no xrt types: posehost.cpp has no access to Monado headers.
 */

#pragma once

#include <stdint.h>

#define HWRX_SHM_NAME "Local\\HuaweiXR_Pose6D"
#define HWRX_SHM_MAGIC 0x37504858u /* 'XHP7' */
#define HWRX_SHM_SIZE 1024

/* DriverPose_t flags, per device. */
#define HWRX_F_POSE_VALID 0x0001u
#define HWRX_F_CONNECTED 0x0002u
#define HWRX_F_DRIFT_YAW 0x0004u
#define HWRX_F_HEAD_MODEL 0x0008u
#define HWRX_F_WIRELESS 0x0010u
/* Set by the producer when vel/angvel/pto were actually filled by the vendor,
 * as opposed to left at zero. */
#define HWRX_F_HAS_VELOCITY 0x0020u
#define HWRX_F_HAS_ANGVEL 0x0040u
#define HWRX_F_HAS_PTO 0x0080u

/* Display block flags. */
#define HWRX_D_EYE_TO_HEAD 0x0001u
#define HWRX_D_PROJECTION 0x0002u
#define HWRX_D_IPD 0x0004u
#define HWRX_D_TIMING 0x0008u
#define HWRX_D_PROPERTIES 0x0010u

/*! Per tracked device, 128 bytes. */
struct hwrx_dev_pose
{
	float pos[3];      /*!< metres, vendor world frame */
	float quat[4];     /*!< x, y, z, w */
	float vel[3];      /*!< m/s, vendor world frame */
	float angvel[3];   /*!< rad/s, vendor world frame */
	float pto;         /*!< poseTimeOffset, seconds, relative to the vsync */
	float wfd_q[4];    /*!< qWorldFromDriverRotation */
	float dfh_q[4];    /*!< qDriverFromHeadRotation */
	float dfh_t[3];    /*!< vecDriverFromHeadTranslation */
	uint32_t flags;    /*!< HWRX_F_* */
	uint32_t result;   /*!< vendor ETrackingResult */
	uint32_t packet;   /*!< vendor packet counter, 0 when unknown */
	uint32_t tick_ms;  /*!< GetTickCount at publish */
	uint32_t reserved;
	uint64_t ts_qpc;   /*!< QueryPerformanceCounter at publish */
};

/*! Haptic request slot, written by the runtime. 12 bytes. */
struct hwrx_haptic
{
	volatile uint32_t seq;
	float amplitude;
	float duration_s;
};

/* Vendor status flags (hwrx_vendor_status::flags). */
#define HWRX_VS_PRESENT 0x0001u        /*!< present is valid (from user interaction events) */
#define HWRX_VS_PRESENT_WORN 0x0002u   /*!< 1 = worn / interacting, 0 = ended */
#define HWRX_VS_BATTERY 0x0004u        /*!< battery percentage known, 0..1 */
#define HWRX_VS_CHARGING 0x0008u       /*!< charging flag known */
#define HWRX_VS_BATTERY_PROVIDED 0x0010u /*!< driver says it provides battery status */

/*! Vendor device state from events and properties (P5-2), written by posehost. */
struct hwrx_vendor_status
{
	uint32_t flags;       /*!< HWRX_VS_* */
	uint32_t present;     /*!< 1 = worn / interacting */
	float battery;        /*!< 0..1 */
	uint32_t charging;    /*!< 1 = charging */
	uint32_t last_event;  /*!< last vendor event type observed, for debugging */
	uint32_t event_count; /*!< number of vendor events observed */
	uint32_t tick_ms;
	uint32_t reserved;
};

/* Vendor device property flags (hwrx_vendor_props::flags). */
#define HWRX_VP_SERIAL 0x0001u
#define HWRX_VP_MODEL 0x0002u
#define HWRX_VP_MANUFACTURER 0x0004u
#define HWRX_VP_FIRMWARE 0x0008u
#define HWRX_VP_HWREV 0x0010u
#define HWRX_VP_IPD 0x0020u
#define HWRX_VP_REFRESH 0x0040u
#define HWRX_VP_EYE_DEPTH 0x0080u
#define HWRX_VP_EYE_HEIGHT 0x0100u
#define HWRX_VP_TRACKING_SYSTEM 0x0200u
#define HWRX_VP_CONTROLLER_TYPE 0x0400u

/*! Device properties captured from the vendor's IVRProperties writes (P5-3). */
struct hwrx_vendor_props
{
	uint32_t flags; /*!< HWRX_VP_* */
	uint32_t reserved;
	float ipd_m;
	float refresh_hz;
	float eye_depth_m;
	float eye_height_m;
	char serial[48];
	char model[48];
	char manufacturer[32];
	char firmware[32];
	char hwrev[32];
	char tracking_system[32];
	uint64_t firmware_version;
	uint32_t tick_ms;
	uint32_t reserved2;
};

struct hwrx_shm_block
{
	uint32_t magic;
	volatile int32_t seq; /* increments on every publish */
	struct hwrx_dev_pose hmd;
	struct hwrx_dev_pose ctrl[2]; /* left, right */
	struct hwrx_haptic haptic[2];

	uint64_t ts_qpc; /* publish time of the whole block */

	/* Display geometry, pushed by the vendor driver through the host. */
	float eye_to_head_l[12]; /* 3x4 row major, metres */
	float eye_to_head_r[12];
	float proj_raw_l[4]; /* left, right, top, bottom tangent angles */
	float proj_raw_r[4];
	float ipd_m;
	float refresh_hz;
	float vsync_to_photons;
	float last_vsync;
	uint32_t disp_flags; /* HWRX_D_* */
	uint32_t reserved2;

	/* P5-2 / P5-3: vendor status (presence, battery) and properties. */
	struct hwrx_vendor_status status;
	struct hwrx_vendor_props props;
};

#if defined(__cplusplus)
static_assert(sizeof(struct hwrx_dev_pose) == 128, "hwrx_dev_pose layout");
static_assert(sizeof(struct hwrx_shm_block) <= HWRX_SHM_SIZE, "block too big");
#else
_Static_assert(sizeof(struct hwrx_dev_pose) == 128, "hwrx_dev_pose layout");
_Static_assert(sizeof(struct hwrx_shm_block) <= HWRX_SHM_SIZE, "block too big");
#endif
